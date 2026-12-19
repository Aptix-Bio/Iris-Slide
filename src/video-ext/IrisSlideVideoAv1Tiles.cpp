// Copyright (c) 2026 Aptix Bio
//
//  IrisSlideVideoAv1Tiles.cpp
//  RTM Encode_40, Encode_42, Decode_17
//
//  One-plane AV1 tiles through VK_KHR_video_encode_av1 (IrisSlideVideoAv1Tiles.hpp). Carried over from the encoder this
//  build removed with its device (ARCHITECTURE D48): the profile and capability checks, the session and its parameters,
//  the constant q-index with rate control disabled, the encode commands, the encode feedback query and the fence-per-slot
//  completion on one owning thread. Learned on NVIDIA (driver 610.88, 2026-12-12) and kept: one encode a video-coding
//  scope, and a reference slot needs maxActiveReferencePictures of 1. New: the device is vk-bootstrap's, memory is VMA's,
//  each tile's 4:2:0 is made on the GPU from pixels the GPU reads where they lie, and the sequence header is D22's full
//  still-picture header.
//
//  A slot is one tile in flight: its compute submission (the shader and the copy into the source picture) signals a
//  semaphore its encode submission waits on, and the encode signals another its readback waits on, a copy on the compute
//  queue of the picture the encode reconstructed into host memory (RTM Encode_45), so the queues need no host wait between
//  them. The source and reconstructed pictures are shared by the compute and encode families (VK_SHARING_MODE_CONCURRENT)
//  where they differ, so no ownership moves.
//
//  RTM Decode_17: a batch of HTJ2K frames queued beside the tiles is decoded on the same thread, on the compute queue,
//  into the arena (IrisSlideVideoFrames.hpp), between the tiles it submits.
//
#include "video-ext/IrisSlideVideoAv1Tiles.hpp"
#include "video-ext/IrisSlideVideoNv12.hpp"
#if IRIS_SLIDE_IRIS_HTJ2K
#include "video-ext/IrisSlideVideoFrames.hpp"
#endif
#include "IrisSlideAv1Tiles.hpp"   // AV1_BIT_DEPTH
#include "IrisSlidePriv.hpp"   // codec_failure; Iris::Buffer_t and Iris::FIFO::Queue through it

#include <algorithm>
#include <array>
#include <atomic>
#include <concepts>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

namespace IrisSlide::VideoExt {
namespace {
// The sequence header's order hint width: AV1's usual 7 bits (libaom's default). Every tile is a key frame, so the hint
// orders no frames; it is present because enable_order_hint is set.
constexpr std::uint8_t ORDER_HINT_BITS = 7;
// A shown key frame refreshes every one of AV1's eight reference frames (AV1 specification 5.9.2).
constexpr std::uint8_t ALL_REFERENCE_FRAMES = 0xFF;
// The tiles in flight at once: enough that one tile's shader, copy and encode overlap the next ones' on the two queues
// and the host's reading of the last one (to measure on the Windows machine, OpenGpuSpeed_48.7).
constexpr std::size_t IN_FLIGHT = 4;
// The stream's room a tile: twice its 8-bit pixels, far above any AV1 key frame of the tile at q-index 0.
constexpr VkDeviceSize STREAM_ROOM_PER_PIXEL = 2;
// The tier's tiles: the encoder's re-cut tiles alone, a whole number of the NV12 shader's workgroups a side.
constexpr std::uint32_t LENGTH = RECUT_TILE;
static_assert(LENGTH % NV12_WORKGROUP_PIXELS_ACROSS == 0 && LENGTH % NV12_WORKGROUP_PIXELS_DOWN == 0);
// A tile's NV12 picture as a buffer holds it, for the copies into the source picture and out of the reconstruction: the
// luma plane, then the interleaved chroma at half the side.
constexpr std::array<VkBufferImageCopy, 2> NV12_PLANES {
    VkBufferImageCopy {.imageSubresource = {VK_IMAGE_ASPECT_PLANE_0_BIT, 0, 0, 1}, .imageExtent = {LENGTH, LENGTH, 1}},
    VkBufferImageCopy {.bufferOffset = VkDeviceSize {LENGTH} * LENGTH, .imageSubresource = {VK_IMAGE_ASPECT_PLANE_1_BIT, 0, 0, 1},
                       .imageExtent = {LENGTH / 2, LENGTH / 2, 1}}};


/// What the encode feedback query writes, the flags the query pool names in their bit order, then the query's status
/// (VK_QUERY_RESULT_WITH_STATUS_BIT_KHR): each a 32-bit value.
struct Feedback {
    std::int32_t offset;   // VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_BUFFER_OFFSET_BIT_KHR: where the frame begins in the stream buffer
    std::int32_t bytes;    // VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_BYTES_WRITTEN_BIT_KHR: the frame's bytes
    std::int32_t status;   // a VkQueryResultStatusKHR
};

/// A tile waiting for a slot: where its pixels are (an arena offset, or its own copy), how they lie, its q-index and
/// its completion.
struct Pending {
    std::size_t               offset = 0;
    Iris::Buffer              pixels;   // null for a tile in the arena
    Iris::Format              format = Iris::FORMAT_R8G8B8;
    std::uint32_t             qindex = 0;
    TileResidence             residence = TileResidence::HOST;   // a tile in the arena: the copy the GPU reads it from
    Av1TileDone               done;
};
#if IRIS_SLIDE_IRIS_HTJ2K
/// RTM Decode_17: frames laid out for the device on the caller's thread (FrameDecoder::prepare), waiting for the thread,
/// and their completion.
struct PendingFrames {
    PreparedFrames prepared;
    FramesDone     done;
};
// The longest the thread waits on a batch of frames when it has nothing else to do, so a tile queued meanwhile waits at
// most this long for its submission.
constexpr std::uint64_t FRAMES_WAIT_NS = 1'000'000;
#else
struct PendingFrames {   // never queued: decode_frames refuses where the build decodes no frames
    FramesDone done;
};
#endif
/// What the thread takes off its queue: a tile, or a batch of frames.
using Work = std::variant<Pending, PendingFrames>;

/// Marks the sequence header OBU at @p at of @p stream a still picture (still_picture 1): a tile of one focal plane is one
/// picture, as D22 and libaom's tiles state, and a driver may write 0 whatever the session asked (NVIDIA's driver 610.88,
/// found 2026-12-17). One bit of the header's first byte; no field moves and the size stays. Throws naming a stream whose
/// OBU there is no full sequence header.
void mark_still_picture (std::span<std::uint8_t> stream, std::size_t at)
{
    if (at >= stream.size() || obu_type_of(stream[at]) != ObuType::SEQUENCE_HEADER || (stream[at] & OBU_HAS_SIZE_FIELD) == 0)
        throw std::runtime_error("the tile's stream has no sized sequence header OBU at byte " + std::to_string(at));
    std::size_t payload = at + 1 + ((stream[at] & OBU_EXTENSION_FLAG) != 0 ? 1 : 0);
    while (payload < stream.size() && (stream[payload] & LEB128_MORE) != 0) ++payload;   // the obu_size's bytes
    ++payload;
    if (payload >= stream.size()) throw std::runtime_error("the tile's sequence header OBU ends before its payload");
    if ((stream[payload] & REDUCED_STILL_PICTURE_HEADER_BIT) != 0)
        throw std::runtime_error("the encode wrote a reduced still-picture header, where D22 asks the full header");
    stream[payload] |= STILL_PICTURE_BIT;
}

/// The failure a completion carries: Iris-Slide's encoder failing, the message naming the cause, made at @p where.
Iris::Result video_failure (std::string message, Iris::Location where = Iris::Location::here()) noexcept
{
    return codec_failure(SlideError::ENCODER_FAILED, std::move(message), where);
}


VkImageMemoryBarrier2 image_barrier (VkImage image, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags2 src_stage,
                                     VkAccessFlags2 src_access, VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access)
{
    return {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, .srcStageMask = src_stage, .srcAccessMask = src_access,
            .dstStageMask = dst_stage, .dstAccessMask = dst_access, .oldLayout = from, .newLayout = to,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = image,
            .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
}
} // namespace

struct Av1Tiles::Impl {
    Device              _device {DeviceUse::AV1_ENCODE};   // declared first, so every object below is destroyed before it
    Device::Impl&       _vk = _device.impl();
    VkPhysicalDevice    _physical = _vk._device._vkb.physical_device.physical_device;
    Queue               _encode = *_vk._encode;
    // The profile every video object names: AV1 Main, 8-bit 4:2:0.
    const VkVideoEncodeAV1ProfileInfoKHR  _av1_profile {.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_AV1_PROFILE_INFO_KHR,
                                                        .stdProfile = STD_VIDEO_AV1_PROFILE_MAIN};
    const VkVideoProfileInfoKHR           _profile {.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR, .pNext = &_av1_profile,
                                                    .videoCodecOperation = VK_VIDEO_CODEC_OPERATION_ENCODE_AV1_BIT_KHR,
                                                    .chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
                                                    .lumaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
                                                    .chromaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR};
    const VkVideoProfileListInfoKHR       _profile_list {.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_LIST_INFO_KHR, .profileCount = 1,
                                                         .pProfiles = &_profile};
    // The profile's capabilities, chained for make_profile's vkGetPhysicalDeviceVideoCapabilitiesKHR to fill.
    VkVideoCapabilitiesKHR                _caps {.sType = VK_STRUCTURE_TYPE_VIDEO_CAPABILITIES_KHR, .pNext = &_encode_caps};
    VkVideoEncodeCapabilitiesKHR          _encode_caps {.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_CAPABILITIES_KHR, .pNext = &_av1_caps};
    VkVideoEncodeAV1CapabilitiesKHR       _av1_caps {.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_AV1_CAPABILITIES_KHR};
    std::vector<std::uint32_t>            _families;   // the families sharing the source picture: compute, then encode
    // The session's memory, the session and its parameters, each destroyed before the one declared above it.
    std::vector<Allocation>       _session_memory;
    OwnedVideoSession             _session;
    OwnedVideoSessionParameters   _parameters;
    std::vector<std::uint8_t>     _sequence_header;
    VkDeviceSize                  _stream_room = 0;
    bool                          _is_reset = false;   // the session's first encode resets it and sets its rate control
    Nv12Pass                      _nv12 {_vk};
    OwnedDescriptorPool           _descriptor_pool;
    OwnedCommandPool              _compute_pool, _encode_pool;
    Buffer                        _arena;
    // RTM Encode_42: the arena's device-local copy, written only by the frames' decode, so a tile the device decoded is
    // read by the NV12 pass without crossing PCIe again; empty where the build decodes no frames.
    Buffer                        _resident;
#if IRIS_SLIDE_IRIS_HTJ2K
    std::unique_ptr<FrameDecoder> _frames;   // RTM Decode_17: made at the first batch of frames, on the thread
#endif

    /// One tile in flight: its pixels' upload buffer, its NV12, its source picture and reconstruction slot, its stream,
    /// its reconstruction's host copy and query, its three command buffers, the semaphores between them and the fence after
    /// the last. Each owner is destroyed before what it was made from: the owners go in reverse order of declaration, and
    /// the command buffers and the descriptor set go with their pools.
    struct Slot {
        Buffer                 upload, nv12, stream, reconstruction;
        Image                  source, dpb;
        OwnedImageView         source_view, dpb_view;
        OwnedQueryPool         query;
        OwnedSemaphore         converted, encoded;
        OwnedFence             read_back;
        VkCommandBuffer        compute = VK_NULL_HANDLE, encode = VK_NULL_HANDLE, readback = VK_NULL_HANDLE;
        VkDescriptorSet        set = VK_NULL_HANDLE;
        std::optional<Pending> tile;   ///< in flight while set
    };
    std::array<Slot, IN_FLIGHT> _slots;

    Iris::FIFO::Queue<Work>    _pending_tiles;
    std::atomic<std::uint64_t> _pending {0};
    std::atomic<bool>          _stopping {false};
    std::thread                _thread;   // declared last: started once everything above is made, joined first

    explicit Impl (std::size_t arena_bytes)
    {
        _families = {_vk._compute.family};
        if (_encode.family != _vk._compute.family) _families.push_back(_encode.family);
        make_profile();
        make_session();
        make_parameters();
        make_pools();
        try {
            // Read by the NV12 shader; written by the GPU's copies of decoded frames' pieces (RTM Decode_17).
            _arena = Buffer(_vk._allocator.get(), arena_bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                            Memory::HOST_RANDOM);
        } catch (const std::runtime_error& failure) {
            refuse(DeviceUse::AV1_ENCODE, "the tile arena of " + std::to_string(arena_bytes) + " bytes is not allocated in host memory the device reads ("
                   + failure.what() + ")");
        }
#if IRIS_SLIDE_IRIS_HTJ2K
        try {
            _resident = Buffer(_vk._allocator.get(), arena_bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                               Memory::DEVICE_LOCAL);
        } catch (const std::runtime_error& failure) {
            refuse(DeviceUse::AV1_ENCODE, "the tile arena's device copy of " + std::to_string(arena_bytes) + " bytes is not allocated in device-local memory ("
                   + failure.what() + ")");
        }
#endif
        for (Slot& slot : _slots) make_slot(slot);
        _thread = std::thread([this] { run(); });
    }

    ~Impl ()
    {
        _stopping.store(true);
        _pending.fetch_add(1);
        _pending.notify_one();
        if (_thread.joinable()) _thread.join();
        _vk._table.deviceWaitIdle();
    }

    void make_profile ()
    {
        const VkResult profiled = _vk._instance_table.getPhysicalDeviceVideoCapabilitiesKHR(_physical, &_profile, &_caps);
        if (profiled != VK_SUCCESS)
            refuse(DeviceUse::AV1_ENCODE, "the AV1 encoder refuses Main 8-bit 4:2:0 (vkGetPhysicalDeviceVideoCapabilitiesKHR: VkResult "
                   + std::to_string(int(profiled)) + ")");
        if (_caps.minCodedExtent.width > LENGTH || _caps.minCodedExtent.height > LENGTH || _caps.maxCodedExtent.width < LENGTH ||
            _caps.maxCodedExtent.height < LENGTH)
            refuse(DeviceUse::AV1_ENCODE, "the AV1 encoder refuses " + std::to_string(LENGTH) + "-pixel tiles");
        if ((_encode_caps.rateControlModes & VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DISABLED_BIT_KHR) == 0)
            refuse(DeviceUse::AV1_ENCODE, "the AV1 encoder offers no constant q-index");
    }

    /// NV12 where the encoder takes it for @p usage; VideoUnavailable where it does not.
    VkFormat nv12_for (VkImageUsageFlags usage)
    {
        const VkPhysicalDeviceVideoFormatInfoKHR info {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VIDEO_FORMAT_INFO_KHR, .pNext = &_profile_list,
                                                       .imageUsage = usage};
        std::uint32_t count = 0;
        check(_vk._instance_table.getPhysicalDeviceVideoFormatPropertiesKHR(_physical, &info, &count, nullptr),
              "vkGetPhysicalDeviceVideoFormatPropertiesKHR");
        std::vector<VkVideoFormatPropertiesKHR> formats(count, {.sType = VK_STRUCTURE_TYPE_VIDEO_FORMAT_PROPERTIES_KHR});
        check(_vk._instance_table.getPhysicalDeviceVideoFormatPropertiesKHR(_physical, &info, &count, formats.data()),
              "vkGetPhysicalDeviceVideoFormatPropertiesKHR");
        for (const VkVideoFormatPropertiesKHR& format : formats)
            if (format.format == VK_FORMAT_G8_B8R8_2PLANE_420_UNORM) return format.format;
        refuse(DeviceUse::AV1_ENCODE, "the AV1 encoder takes no NV12 picture for image usage " + std::to_string(usage));
    }

    void make_session ()
    {
        // One reference slot (VUID-VkVideoSessionCreateInfoKHR-maxDpbSlots-04850: with one, one active).
        static const VkExtensionProperties header {VK_STD_VULKAN_VIDEO_CODEC_AV1_ENCODE_EXTENSION_NAME,
                                                   VK_STD_VULKAN_VIDEO_CODEC_AV1_ENCODE_SPEC_VERSION};
        const VkVideoSessionCreateInfoKHR info {
            .sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_CREATE_INFO_KHR, .queueFamilyIndex = _encode.family, .pVideoProfile = &_profile,
            .pictureFormat = nv12_for(VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR | VK_IMAGE_USAGE_TRANSFER_DST_BIT),
            .maxCodedExtent = {LENGTH, LENGTH},
            // RTM Encode_45: copied out
            .referencePictureFormat = nv12_for(VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR | VK_IMAGE_USAGE_TRANSFER_SRC_BIT),
            .maxDpbSlots = 1, .maxActiveReferencePictures = 1, .pStdHeaderVersion = &header};
        _session = OwnedVideoSession::made(_vk._table, &vkb::DispatchTable::createVideoSessionKHR, info, "vkCreateVideoSessionKHR");
        const VkVideoSessionKHR session = _session.get();
        std::uint32_t count = 0;
        check(_vk._table.getVideoSessionMemoryRequirementsKHR(session, &count, nullptr), "vkGetVideoSessionMemoryRequirementsKHR");
        std::vector<VkVideoSessionMemoryRequirementsKHR> needs(count, {.sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_MEMORY_REQUIREMENTS_KHR});
        check(_vk._table.getVideoSessionMemoryRequirementsKHR(session, &count, needs.data()), "vkGetVideoSessionMemoryRequirementsKHR");
        std::vector<VkBindVideoSessionMemoryInfoKHR> binds;
        for (const VkVideoSessionMemoryRequirementsKHR& need : needs) {
            _session_memory.emplace_back(_vk._allocator.get(), need.memoryRequirements);
            binds.push_back({.sType = VK_STRUCTURE_TYPE_BIND_VIDEO_SESSION_MEMORY_INFO_KHR, .memoryBindIndex = need.memoryBindIndex,
                             .memory = _session_memory.back().get(), .memoryOffset = _session_memory.back().offset(),
                             .memorySize = need.memoryRequirements.size});
        }
        check(_vk._table.bindVideoSessionMemoryKHR(session, std::uint32_t(binds.size()), binds.data()), "vkBindVideoSessionMemoryKHR");
    }

    void make_parameters ()
    {
        // D22's sequence header: Main, 8-bit 4:2:0, BT.601 matrix at full range, and for a tile of one plane the full
        // still-picture header (still_picture 1, reduced_still_picture_header 0), which every decoder reads.
        const StdVideoAV1ColorConfig color {
            .flags = {.color_range = 1, .color_description_present_flag = 1},
            .BitDepth = AV1_BIT_DEPTH,   // D22's samples, as the profile's VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR states
            .subsampling_x = 1, .subsampling_y = 1,
            .color_primaries = STD_VIDEO_AV1_COLOR_PRIMARIES_UNSPECIFIED,
            .transfer_characteristics = STD_VIDEO_AV1_TRANSFER_CHARACTERISTICS_UNSPECIFIED,
            .matrix_coefficients = STD_VIDEO_AV1_MATRIX_COEFFICIENTS_BT_601};
        std::uint8_t bits = 1;
        while ((1U << bits) < LENGTH) ++bits;
        const StdVideoAV1SequenceHeader sequence {
            .flags = {.still_picture = 1, .reduced_still_picture_header = 0, .enable_filter_intra = 1, .enable_intra_edge_filter = 1,
                      .enable_order_hint = 1, .enable_cdef = 1},
            .seq_profile = STD_VIDEO_AV1_PROFILE_MAIN,
            .frame_width_bits_minus_1 = std::uint8_t(bits - 1), .frame_height_bits_minus_1 = std::uint8_t(bits - 1),
            .max_frame_width_minus_1 = std::uint16_t(LENGTH - 1), .max_frame_height_minus_1 = std::uint16_t(LENGTH - 1),
            .order_hint_bits_minus_1 = ORDER_HINT_BITS - 1,
            .pColorConfig = &color};
        const VkVideoEncodeAV1SessionParametersCreateInfoKHR av1 {.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_AV1_SESSION_PARAMETERS_CREATE_INFO_KHR,
                                                                  .pStdSequenceHeader = &sequence};
        const VkVideoSessionParametersCreateInfoKHR info {.sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_PARAMETERS_CREATE_INFO_KHR, .pNext = &av1,
                                                          .videoSession = _session.get()};
        _parameters = OwnedVideoSessionParameters::made(_vk._table, &vkb::DispatchTable::createVideoSessionParametersKHR, info,
                                                        "vkCreateVideoSessionParametersKHR");
        const VkVideoEncodeSessionParametersGetInfoKHR get {.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_SESSION_PARAMETERS_GET_INFO_KHR,
                                                            .videoSessionParameters = _parameters.get()};
        std::size_t size = 0;
        check(_vk._table.getEncodedVideoSessionParametersKHR(&get, nullptr, &size, nullptr), "vkGetEncodedVideoSessionParametersKHR");
        _sequence_header.resize(size);
        check(_vk._table.getEncodedVideoSessionParametersKHR(&get, nullptr, &size, _sequence_header.data()),
              "vkGetEncodedVideoSessionParametersKHR");
        const VkDeviceSize align = std::max(_caps.minBitstreamBufferOffsetAlignment, _caps.minBitstreamBufferSizeAlignment);
        _stream_room = (VkDeviceSize {LENGTH} * LENGTH * STREAM_ROOM_PER_PIXEL + align - 1) / align * align;
    }

    void make_pools ()
    {
        const VkDescriptorPoolSize sizes {.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = Nv12Pass::BUFFERS * IN_FLIGHT};
        const VkDescriptorPoolCreateInfo descriptors {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                                      .maxSets = IN_FLIGHT, .poolSizeCount = 1, .pPoolSizes = &sizes};
        _descriptor_pool = OwnedDescriptorPool::made(_vk._table, &vkb::DispatchTable::createDescriptorPool, descriptors, "vkCreateDescriptorPool");
        for (const auto& [owned, family] : {std::pair {&_compute_pool, _vk._compute.family}, std::pair {&_encode_pool, _encode.family}}) {
            const VkCommandPoolCreateInfo info {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                                .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = family};
            *owned = OwnedCommandPool::made(_vk._table, &vkb::DispatchTable::createCommandPool, info, "vkCreateCommandPool");
        }
    }

    VkCommandBuffer command_buffer (const OwnedCommandPool& pool)
    {
        const VkCommandBufferAllocateInfo info {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool.get(),
                                                .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
        VkCommandBuffer command = VK_NULL_HANDLE;
        check(_vk._table.allocateCommandBuffers(&info, &command), "vkAllocateCommandBuffers");
        return command;
    }

    OwnedImageView view_of (const Image& image)
    {
        const VkImageViewCreateInfo info {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = image.get(),
                                          .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM,
                                          .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        return OwnedImageView::made(_vk._table, &vkb::DispatchTable::createImageView, info, "vkCreateImageView");
    }

    void make_slot (Slot& slot)
    {
        const VmaAllocator allocator = _vk._allocator.get();
        const VkDeviceSize pixels = VkDeviceSize {LENGTH} * LENGTH;
        slot.upload = Buffer(allocator, pixels * RGBA_BYTES, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, Memory::HOST_WRITTEN);
        slot.nv12 = Buffer(allocator, nv12_bytes(LENGTH), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                           Memory::DEVICE_LOCAL);
        // The host reads each tile's stream once, so host-cached memory, which VMA gives random host access.
        slot.stream = Buffer(allocator, _stream_room, VK_BUFFER_USAGE_VIDEO_ENCODE_DST_BIT_KHR, Memory::HOST_RANDOM, &_profile_list);
        slot.reconstruction = Buffer(allocator, nv12_bytes(LENGTH), VK_BUFFER_USAGE_TRANSFER_DST_BIT, Memory::HOST_RANDOM);   // read once by the host
        // The source picture and the reconstruction slot: one NV12 picture of the profile, differing only in usage.
        const auto picture = [this](VkImageUsageFlags usage) {
            return VkImageCreateInfo {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .pNext = &_profile_list, .imageType = VK_IMAGE_TYPE_2D,
                                      .format = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, .extent = {LENGTH, LENGTH, 1}, .mipLevels = 1,
                                      .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage,
                                      .sharingMode = _families.size() > 1 ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE,
                                      .queueFamilyIndexCount = std::uint32_t(_families.size()), .pQueueFamilyIndices = _families.data(),
                                      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
        };
        slot.source = Image(allocator, picture(VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR | VK_IMAGE_USAGE_TRANSFER_DST_BIT));
        // RTM Encode_45: copied out on the compute queue
        slot.dpb = Image(allocator, picture(VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR | VK_IMAGE_USAGE_TRANSFER_SRC_BIT));
        slot.source_view = view_of(slot.source);
        slot.dpb_view = view_of(slot.dpb);
        const VkQueryPoolVideoEncodeFeedbackCreateInfoKHR feedback {
            .sType = VK_STRUCTURE_TYPE_QUERY_POOL_VIDEO_ENCODE_FEEDBACK_CREATE_INFO_KHR, .pNext = &_profile,
            .encodeFeedbackFlags = VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_BUFFER_OFFSET_BIT_KHR
                                 | VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_BYTES_WRITTEN_BIT_KHR};
        const VkQueryPoolCreateInfo query {.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .pNext = &feedback,
                                           .queryType = VK_QUERY_TYPE_VIDEO_ENCODE_FEEDBACK_KHR, .queryCount = 1};
        slot.query = OwnedQueryPool::made(_vk._table, &vkb::DispatchTable::createQueryPool, query, "vkCreateQueryPool");
        make_semaphores(slot);
        slot.read_back = OwnedFence::made(_vk._table, &vkb::DispatchTable::createFence, VkFenceCreateInfo {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO},
                                          "vkCreateFence");
        slot.compute = command_buffer(_compute_pool);
        slot.encode = command_buffer(_encode_pool);
        slot.readback = command_buffer(_compute_pool);
        const VkDescriptorSetLayout set_layout = _nv12.set_layout();
        const VkDescriptorSetAllocateInfo set {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                               .descriptorPool = _descriptor_pool.get(), .descriptorSetCount = 1, .pSetLayouts = &set_layout};
        check(_vk._table.allocateDescriptorSets(&set, &slot.set), "vkAllocateDescriptorSets");
    }

    /// The slot's two semaphores, fresh: the conversion's, which the encode waits on, and the encode's, which the readback
    /// waits on.
    void make_semaphores (Slot& slot)
    {
        for (OwnedSemaphore* semaphore : {&slot.converted, &slot.encoded})
            *semaphore = OwnedSemaphore::made(_vk._table, &vkb::DispatchTable::createSemaphore,
                                              VkSemaphoreCreateInfo {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO}, "vkCreateSemaphore");
    }

    void run () noexcept
    {
        Iris::FIFO::Queue<Work>::Consumer consumer(_pending_tiles);
        std::size_t next = 0, in_flight = 0;
        for (;;) {
            Slot& slot = _slots[next];
            if (slot.tile) { finish(slot); --in_flight; }
            pump_frames();   // RTM Decode_17: batches of frames done delivered, queued ones submitted, with no wait
            const std::uint64_t seen = _pending.load();
            std::atomic_thread_fence(std::memory_order_seq_cst);   // IrisQueue.hpp: a consumer about to sleep
            std::optional<Work> work = consumer.pop();
            if (work && std::holds_alternative<PendingFrames>(*work)) {   // RTM Decode_17: decoded between the tiles
                enqueue_frames(std::get<PendingFrames>(*work));
                continue;
            }
            if (work) {
                slot.tile = std::move(std::get<Pending>(*work));
                submit(slot);
                if (slot.tile) ++in_flight;   // a failed submit delivered its tile's error and cleared the slot
                next = (next + 1) % IN_FLIGHT;
                continue;
            }
            if (in_flight > 0) {   // nothing new: deliver the oldest in flight
                if (finish_oldest(next)) --in_flight;
                continue;
            }
            if (is_decoding_frames()) {   // nothing new and no tile in flight: wait a moment on the frames' oldest batch
                wait_frames();
                continue;
            }
            if (_stopping.load()) break;
            _pending.wait(seen);
        }
        constexpr const char* RELEASED = "the Vulkan video AV1 encoder was released before this work was done";
        for (std::optional<Work> work = consumer.pop(); work; work = consumer.pop()) {
            if (std::holds_alternative<PendingFrames>(*work)) std::get<PendingFrames>(*work).done({}, video_failure(RELEASED));
            else std::get<Pending>(*work).done(nullptr, nullptr, video_failure(RELEASED));
        }
    }

    // RTM Decode_17: the frames' batches, on this thread alone: queued to the decoder (made at the first), its finished
    // batches delivered and its queued ones submitted between the tiles, and a short wait on them when nothing else waits.
    void enqueue_frames (PendingFrames& frames) noexcept
    {
#if IRIS_SLIDE_IRIS_HTJ2K
        try {
            if (!_frames) _frames = std::make_unique<FrameDecoder>(_vk);
            _frames->enqueue(std::move(frames.prepared), std::move(frames.done));
            _frames->pump(_arena, _resident);
        } catch (const std::exception& error) {
            if (frames.done) frames.done({}, video_failure(std::string("Vulkan: ") + error.what()));
        }
#else
        frames.done({}, video_failure("this build decodes no frames on the device"));
#endif
    }
    void pump_frames () noexcept
    {
#if IRIS_SLIDE_IRIS_HTJ2K
        if (_frames) _frames->pump(_arena, _resident);
#endif
    }
    bool is_decoding_frames () const noexcept
    {
#if IRIS_SLIDE_IRIS_HTJ2K
        return _frames && _frames->is_busy();
#else
        return false;
#endif
    }
    void wait_frames () noexcept
    {
#if IRIS_SLIDE_IRIS_HTJ2K
        _frames->wait(_arena, _resident, FRAMES_WAIT_NS);
#endif
    }

    /// Delivers the slot in flight submitted longest ago: the first holding a tile after `next`, the slot the next tile
    /// takes; false when no slot holds one.
    [[nodiscard]] bool finish_oldest (std::size_t next) noexcept
    {
        for (std::size_t k = 1; k < IN_FLIGHT; ++k) {
            Slot& oldest = _slots[(next + k) % IN_FLIGHT];
            if (!oldest.tile) continue;
            finish(oldest);
            return true;
        }
        return false;
    }

    /// The slot's tile's pixels, made visible to the GPU: the buffer they are in and their first byte there.
    std::pair<VkBuffer, VkDeviceSize> source_of (Slot& slot)
    {
        Pending& tile = *slot.tile;
        if (!tile.pixels && tile.residence == TileResidence::DEVICE) return {_resident.get(), tile.offset};
        if (!tile.pixels) {
            const VkDeviceSize bytes = VkDeviceSize {LENGTH} * LENGTH * bytes_per_pixel(tile.format);
            _arena.flush(tile.offset, bytes);
            return {_arena.get(), tile.offset};
        }
        std::memcpy(slot.upload.mapped(), tile.pixels->data(), tile.pixels->size());
        slot.upload.flush(0, tile.pixels->size());
        return {slot.upload.get(), 0};
    }

    void record_conversion (Slot& slot, VkBuffer source, VkDeviceSize source_offset)
    {
        const vkb::DispatchTable& vk = _vk._table;
        begin_one_time(vk, slot.compute);
        // RTM Encode_42: the frames' copies into the arena's device copy, recorded by an earlier submission on this queue,
        // made visible to the shader's read.
        barrier(vk, slot.compute, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
        _nv12.record(slot.compute, slot.set, source, source_offset, slot.tile->format, slot.nv12.get(), LENGTH);
        // The shader's NV12 copied into the source picture, which the encode then reads.
        const VkBufferMemoryBarrier2 written {.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
                                              .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                                              .srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                                              .dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT,
                                              .dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT,
                                              .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                              .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                              .buffer = slot.nv12.get(), .offset = 0, .size = VK_WHOLE_SIZE};
        const VkImageMemoryBarrier2 to_copy = image_barrier(slot.source.get(), VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                                            VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE, VK_PIPELINE_STAGE_2_COPY_BIT,
                                                            VK_ACCESS_2_TRANSFER_WRITE_BIT);
        const VkDependencyInfo before_copy {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .bufferMemoryBarrierCount = 1,
                                            .pBufferMemoryBarriers = &written, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &to_copy};
        vk.cmdPipelineBarrier2(slot.compute, &before_copy);
        vk.cmdCopyBufferToImage(slot.compute, slot.nv12.get(), slot.source.get(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                std::uint32_t(NV12_PLANES.size()), NV12_PLANES.data());
        check(vk.endCommandBuffer(slot.compute), "vkEndCommandBuffer");
    }

    void record_encode (Slot& slot)
    {
        const vkb::DispatchTable& vk = _vk._table;
        begin_one_time(vk, slot.encode);
        // The source picture, copied on the compute queue, made the encode's: the semaphore orders the copy before every
        // command here, so the transition starts from it.
        const std::array<VkImageMemoryBarrier2, 2> pictures {
            image_barrier(slot.source.get(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_VIDEO_ENCODE_SRC_KHR,
                          VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_NONE, VK_PIPELINE_STAGE_2_VIDEO_ENCODE_BIT_KHR,
                          VK_ACCESS_2_VIDEO_ENCODE_READ_BIT_KHR),
            image_barrier(slot.dpb.get(), VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_VIDEO_ENCODE_DPB_KHR, VK_PIPELINE_STAGE_2_NONE,
                          VK_ACCESS_2_NONE, VK_PIPELINE_STAGE_2_VIDEO_ENCODE_BIT_KHR,
                          VK_ACCESS_2_VIDEO_ENCODE_READ_BIT_KHR | VK_ACCESS_2_VIDEO_ENCODE_WRITE_BIT_KHR)};
        const VkDependencyInfo before_encode {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                                              .imageMemoryBarrierCount = std::uint32_t(pictures.size()), .pImageMemoryBarriers = pictures.data()};
        vk.cmdPipelineBarrier2(slot.encode, &before_encode);
        vk.cmdResetQueryPool(slot.encode, slot.query.get(), 0, 1);
        const VkVideoPictureResourceInfoKHR dpb {.sType = VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR, .codedExtent = {LENGTH, LENGTH},
                                                 .imageViewBinding = slot.dpb_view.get()};
        const VkVideoReferenceSlotInfoKHR bound {.sType = VK_STRUCTURE_TYPE_VIDEO_REFERENCE_SLOT_INFO_KHR, .slotIndex = -1, .pPictureResource = &dpb};
        const VkVideoEncodeRateControlInfoKHR rate {.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_RATE_CONTROL_INFO_KHR,
                                                    .rateControlMode = VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DISABLED_BIT_KHR};
        const VkVideoBeginCodingInfoKHR coding {.sType = VK_STRUCTURE_TYPE_VIDEO_BEGIN_CODING_INFO_KHR, .pNext = _is_reset ? &rate : nullptr,
                                                .videoSession = _session.get(), .videoSessionParameters = _parameters.get(),
                                                .referenceSlotCount = 1, .pReferenceSlots = &bound};
        vk.cmdBeginVideoCodingKHR(slot.encode, &coding);
        if (!_is_reset) {   // the session's first use: reset, then a constant q-index; submit() marks it reset once submitted
            const VkVideoCodingControlInfoKHR control {
                .sType = VK_STRUCTURE_TYPE_VIDEO_CODING_CONTROL_INFO_KHR, .pNext = &rate,
                .flags = VK_VIDEO_CODING_CONTROL_RESET_BIT_KHR | VK_VIDEO_CODING_CONTROL_ENCODE_RATE_CONTROL_BIT_KHR};
            vk.cmdControlVideoCodingKHR(slot.encode, &control);
        }
        const std::uint32_t qindex = std::clamp(slot.tile->qindex, _av1_caps.minQIndex, _av1_caps.maxQIndex);
        const StdVideoAV1Quantization quantization {.base_q_idx = std::uint8_t(qindex)};
        const StdVideoEncodeAV1PictureInfo std_picture {
            .flags = {.error_resilient_mode = 1, .show_frame = 1},
            .frame_type = STD_VIDEO_AV1_FRAME_TYPE_KEY,
            .primary_ref_frame = STD_VIDEO_AV1_PRIMARY_REF_NONE,
            .refresh_frame_flags = ALL_REFERENCE_FRAMES,
            .render_width_minus_1 = std::uint16_t(LENGTH - 1), .render_height_minus_1 = std::uint16_t(LENGTH - 1),
            .TxMode = STD_VIDEO_AV1_TX_MODE_SELECT,
            .pQuantization = &quantization};
        VkVideoEncodeAV1PictureInfoKHR av1_picture {.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_AV1_PICTURE_INFO_KHR,
                                                    .predictionMode = VK_VIDEO_ENCODE_AV1_PREDICTION_MODE_INTRA_ONLY_KHR,
                                                    .rateControlGroup = VK_VIDEO_ENCODE_AV1_RATE_CONTROL_GROUP_INTRA_KHR,
                                                    .constantQIndex = qindex, .pStdPictureInfo = &std_picture};
        // No reference names a slot: every index -1, filled by a loop so the count stays the header's
        // VK_MAX_VIDEO_AV1_REFERENCES_PER_FRAME_KHR.
        for (std::int32_t& reference : av1_picture.referenceNameSlotIndices) reference = -1;
        const StdVideoEncodeAV1ReferenceInfo reference_info {.frame_type = STD_VIDEO_AV1_FRAME_TYPE_KEY};
        const VkVideoEncodeAV1DpbSlotInfoKHR dpb_info {.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_AV1_DPB_SLOT_INFO_KHR,
                                                       .pStdReferenceInfo = &reference_info};
        const VkVideoReferenceSlotInfoKHR setup {.sType = VK_STRUCTURE_TYPE_VIDEO_REFERENCE_SLOT_INFO_KHR, .pNext = &dpb_info, .slotIndex = 0,
                                                 .pPictureResource = &dpb};
        const VkVideoEncodeInfoKHR encode {.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_INFO_KHR, .pNext = &av1_picture,
                                           .dstBuffer = slot.stream.get(), .dstBufferRange = _stream_room,
                                           .srcPictureResource = {.sType = VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR,
                                                                  .codedExtent = {LENGTH, LENGTH},
                                                                  .imageViewBinding = slot.source_view.get()},
                                           .pSetupReferenceSlot = &setup};
        vk.cmdBeginQuery(slot.encode, slot.query.get(), 0, 0);
        vk.cmdEncodeVideoKHR(slot.encode, &encode);
        vk.cmdEndQuery(slot.encode, slot.query.get(), 0);
        const VkVideoEndCodingInfoKHR end {.sType = VK_STRUCTURE_TYPE_VIDEO_END_CODING_INFO_KHR};
        vk.cmdEndVideoCodingKHR(slot.encode, &end);
        check(vk.endCommandBuffer(slot.encode), "vkEndCommandBuffer");
    }

    /// RTM Encode_45: the picture the encode reconstructed, copied by the compute queue into the slot's host memory, its
    /// luma plane then its interleaved chroma (NV12, as the conversion wrote the source), for the host to read once.
    void record_readback (Slot& slot)
    {
        const vkb::DispatchTable& vk = _vk._table;
        begin_one_time(vk, slot.readback);
        // The encode's semaphore orders it before every command here, so the transition starts from the encode's layout.
        const VkImageMemoryBarrier2 to_copy = image_barrier(slot.dpb.get(), VK_IMAGE_LAYOUT_VIDEO_ENCODE_DPB_KHR, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                                            VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_NONE, VK_PIPELINE_STAGE_2_COPY_BIT,
                                                            VK_ACCESS_2_TRANSFER_READ_BIT);
        const VkDependencyInfo before_copy {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &to_copy};
        vk.cmdPipelineBarrier2(slot.readback, &before_copy);
        vk.cmdCopyImageToBuffer(slot.readback, slot.dpb.get(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, slot.reconstruction.get(),
                                std::uint32_t(NV12_PLANES.size()), NV12_PLANES.data());
        barrier(vk, slot.readback, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
        check(vk.endCommandBuffer(slot.readback), "vkEndCommandBuffer");
    }

    void submit (Slot& slot) noexcept
    {
        bool is_submitted = false;   // a submission of the slot's is in flight, signaling one of its semaphores
        try {
            const auto [source, source_offset] = source_of(slot);
            record_conversion(slot, source, source_offset);
            record_encode(slot);
            record_readback(slot);
            const vkb::DispatchTable& vk = _vk._table;
            const VkCommandBufferSubmitInfo compute {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = slot.compute};
            const VkSemaphoreSubmitInfo converted {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = slot.converted.get(),
                                                   .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
            const VkSubmitInfo2 convert {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .commandBufferInfoCount = 1, .pCommandBufferInfos = &compute,
                                         .signalSemaphoreInfoCount = 1, .pSignalSemaphoreInfos = &converted};
            check(vk.queueSubmit2(_vk._compute.queue, 1, &convert, VK_NULL_HANDLE), "vkQueueSubmit2 (the tile's NV12)");
            is_submitted = true;
            const VkCommandBufferSubmitInfo encoding {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = slot.encode};
            const VkSemaphoreSubmitInfo encoded {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = slot.encoded.get(),
                                                 .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
            const VkSubmitInfo2 encode {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .waitSemaphoreInfoCount = 1, .pWaitSemaphoreInfos = &converted,
                                        .commandBufferInfoCount = 1, .pCommandBufferInfos = &encoding,
                                        .signalSemaphoreInfoCount = 1, .pSignalSemaphoreInfos = &encoded};
            check(vk.queueSubmit2(_encode.queue, 1, &encode, VK_NULL_HANDLE), "vkQueueSubmit2 (the tile's encode)");
            _is_reset = true;
            const VkCommandBufferSubmitInfo reading {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = slot.readback};
            const VkSubmitInfo2 read {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .waitSemaphoreInfoCount = 1, .pWaitSemaphoreInfos = &encoded,
                                      .commandBufferInfoCount = 1, .pCommandBufferInfos = &reading};
            check(vk.queueSubmit2(_vk._compute.queue, 1, &read, slot.read_back.get()), "vkQueueSubmit2 (the tile's reconstruction)");
        } catch (const std::exception& error) {
            std::string why = std::string("Vulkan video: ") + error.what();
            if (is_submitted) why += settled(slot);
            Pending tile = std::move(*slot.tile);
            slot.tile.reset();
            tile.done(nullptr, nullptr, video_failure(why));
        }
    }

    /// After a submission whose successor was not submitted: the device drained, so the tile's pixels are no longer read
    /// and its completion may let them go, and the slot given fresh semaphores, since one may be left signaled with no wait
    /// to unsignal it. Returns what failed, or nothing.
    std::string settled (Slot& slot) noexcept
    {
        try {
            check(_vk._table.deviceWaitIdle(), "vkDeviceWaitIdle");
            make_semaphores(slot);
            return {};
        } catch (const std::exception& error) {
            return std::string("; then ") + error.what();
        }
    }

    void finish (Slot& slot) noexcept
    {
        Pending tile = std::move(*slot.tile);
        slot.tile.reset();
        try {
            const vkb::DispatchTable& vk = _vk._table;
            const VkFence fence = slot.read_back.get();
            check(vk.waitForFences(1, &fence, VK_TRUE, FENCE_TIMEOUT_NS), "vkWaitForFences (60 s)");
            check(vk.resetFences(1, &fence), "vkResetFences");
            Feedback feedback {};
            check(vk.getQueryPoolResults(slot.query.get(), 0, 1, sizeof(feedback), &feedback, sizeof(feedback),
                                         VK_QUERY_RESULT_WITH_STATUS_BIT_KHR),
                  "vkGetQueryPoolResults");
            if (feedback.status != VK_QUERY_RESULT_STATUS_COMPLETE_KHR)
                throw std::runtime_error("the tile's encode ended with query status " + std::to_string(feedback.status));
            if (feedback.offset < 0 || feedback.bytes <= 0 || VkDeviceSize(feedback.offset) + VkDeviceSize(feedback.bytes) > _stream_room)
                throw std::runtime_error("the encode reports " + std::to_string(feedback.bytes) + " bytes at offset " + std::to_string(feedback.offset)
                                         + ", outside the stream's " + std::to_string(_stream_room) + " bytes of room");
            const auto offset = std::uint32_t(feedback.offset), bytes = std::uint32_t(feedback.bytes);
            slot.stream.invalidate(offset, bytes);
            const std::uint8_t* frame = slot.stream.mapped() + offset;
            // The stream opens with a temporal delimiter and the sequence header, each added where the driver wrote none;
            // the frame is read once, from the memory the encode wrote, into the buffer the tile's completion takes.
            const bool has_delimiter = bytes >= TEMPORAL_DELIMITER.size() && std::equal(TEMPORAL_DELIMITER.begin(), TEMPORAL_DELIMITER.end(), frame);
            const std::size_t first_obu = has_delimiter ? TEMPORAL_DELIMITER.size() : 0;
            if (first_obu >= bytes) throw std::runtime_error("the encode wrote a temporal delimiter and no frame");
            const bool has_header = obu_type_of(frame[first_obu]) == ObuType::SEQUENCE_HEADER;
            const std::size_t stream_bytes = (has_delimiter ? 0 : TEMPORAL_DELIMITER.size()) + (has_header ? 0 : _sequence_header.size()) + bytes;
            Iris::Buffer stream = Iris::Create_strong_buffer(stream_bytes);
            if (!stream) throw std::runtime_error("a stream buffer of " + std::to_string(stream_bytes) + " bytes was not allocated");
            if (!has_delimiter) std::memcpy(stream->append(TEMPORAL_DELIMITER.size()), TEMPORAL_DELIMITER.data(), TEMPORAL_DELIMITER.size());
            if (!has_header) std::memcpy(stream->append(_sequence_header.size()), _sequence_header.data(), _sequence_header.size());
            std::memcpy(stream->append(bytes), frame, bytes);
            // the sequence header follows the delimiter
            mark_still_picture({static_cast<std::uint8_t*>(stream->data()), stream->size()}, TEMPORAL_DELIMITER.size());
            // RTM Encode_45: the reconstruction read once, from the memory the readback wrote.
            slot.reconstruction.invalidate(0, slot.reconstruction.bytes());
            Iris::Buffer reconstruction = Iris::Copy_strong_buffer_from_data(slot.reconstruction.mapped(), std::size_t(slot.reconstruction.bytes()));
            if (!reconstruction) throw std::runtime_error("a reconstruction buffer of " + std::to_string(slot.reconstruction.bytes()) + " bytes was not allocated");
            tile.done(std::move(stream), std::move(reconstruction), Iris::Result::success());
        } catch (const std::exception& error) {
            tile.done(nullptr, nullptr, video_failure(std::string("Vulkan video: ") + error.what()));
        }
    }

    void push (Work&& tile)
    {
        _pending_tiles.push(std::move(tile));
        _pending.fetch_add(1);   // after the push: the encoder's fence-then-pop sees it, or sees this count change
        _pending.notify_one();
    }
};

namespace {
/// A tile's bytes in @p format, which the NV12 shader reads: R, G, B, with or without A. Throws std::invalid_argument for
/// another format, since the shader reads its channels in that order.
std::size_t tile_bytes (Iris::Format format)
{
    if (format != Iris::FORMAT_R8G8B8 && format != Iris::FORMAT_R8G8B8A8)
        throw std::invalid_argument("Vulkan video: a tile's format " + std::to_string(int(format)) + " is not FORMAT_R8G8B8 or FORMAT_R8G8B8A8");
    return std::size_t {LENGTH} * LENGTH * bytes_per_pixel(format);
}

/// The encoder made, any failure while it starts being Vulkan video not starting on this machine (a driver whose session,
/// memory or parameters fail), so the encoder passes to libaom naming it (OpenGpuFallback_48.11). A refusal of the
/// caller's arguments stays std::invalid_argument.
template <class Impl>
    requires std::constructible_from<Impl, std::size_t>
std::unique_ptr<Impl> started (std::size_t arena_bytes)
{
    try {
        return std::make_unique<Impl>(arena_bytes);
    } catch (const VideoUnavailable&) {
        throw;
    } catch (const std::invalid_argument&) {
        throw;
    } catch (const std::runtime_error& failure) {
        refuse(DeviceUse::AV1_ENCODE, failure.what());
    }
}
} // namespace

Av1Tiles::Av1Tiles (std::size_t arena_bytes) : _impl(started<Impl>(arena_bytes)) {}
Av1Tiles::~Av1Tiles () = default;

std::span<std::uint8_t> Av1Tiles::arena () const noexcept
{
    return {_impl->_arena.mapped(), std::size_t(_impl->_arena.bytes())};
}

void Av1Tiles::encode_arena (std::size_t offset, Iris::Format format, std::uint32_t qindex, TileResidence residence, Av1TileDone done)
{
    const std::size_t bytes = tile_bytes(format);
    if (offset % WORD_BYTES != 0 || offset > _impl->_arena.bytes() || _impl->_arena.bytes() - offset < bytes)
        throw std::invalid_argument("Vulkan video: a tile of " + std::to_string(bytes) + " bytes at offset " + std::to_string(offset)
                                    + " is not wholly and word-aligned in the arena of " + std::to_string(_impl->_arena.bytes()) + " bytes");
    if (residence == TileResidence::DEVICE && !decodes_frames())
        throw std::invalid_argument("Vulkan video: a tile read from the arena's device copy, which a build that decodes no frames does not hold");
    _impl->push(Pending {.offset = offset, .format = format, .qindex = qindex, .residence = residence, .done = std::move(done)});
}

void Av1Tiles::encode_pixels (std::span<const std::uint8_t> pixels, Iris::Format format, std::uint32_t qindex, Av1TileDone done)
{
    const std::size_t bytes = tile_bytes(format);
    if (pixels.size() < bytes)
        throw std::invalid_argument("Vulkan video: a tile takes " + std::to_string(bytes) + " bytes, not " + std::to_string(pixels.size()));
    Iris::Buffer copy = Iris::Copy_strong_buffer_from_data(pixels.data(), bytes);
    if (!copy) throw std::runtime_error("Vulkan video: a tile's copy of " + std::to_string(bytes) + " bytes was not allocated");
    _impl->push(Pending {.pixels = std::move(copy), .format = format, .qindex = qindex, .done = std::move(done)});
}

bool Av1Tiles::decodes_frames () const noexcept
{
#if IRIS_SLIDE_IRIS_HTJ2K
    return true;
#else
    return false;
#endif
}

void Av1Tiles::decode_frames (std::uint32_t columns, std::uint32_t rows, std::vector<ArenaFrame> frames, FramesDone done)
{
    if (!decodes_frames()) throw std::invalid_argument("Vulkan: this build decodes no frames on the device (Iris-HTJ2K's GPU stages)");
    // Each piece within its frame and wholly in the arena, its rows apart by at least its width.
    const std::size_t arena_bytes = _impl->_arena.bytes();
    for (const ArenaFrame& frame : frames)
        for (const ArenaPiece& piece : frame.pieces) {
            const std::size_t row_bytes = std::size_t {piece.width} * RGB_BYTES;
            // Short-circuited in this order, so the last test divides by a pitch of at least one row and subtracts nothing past 0.
            const bool is_placed = piece.width != 0 && piece.height != 0 && piece.frame_x <= columns && columns - piece.frame_x >= piece.width
                                && piece.frame_y <= rows && rows - piece.frame_y >= piece.height && piece.arena_pitch >= row_bytes
                                && piece.arena_offset <= arena_bytes && arena_bytes - piece.arena_offset >= row_bytes
                                && (arena_bytes - piece.arena_offset - row_bytes) / piece.arena_pitch >= piece.height - 1;
            if (!is_placed)
                throw std::invalid_argument("Vulkan: a piece of " + std::to_string(piece.width) + " x " + std::to_string(piece.height) + " at ("
                                            + std::to_string(piece.frame_x) + ", " + std::to_string(piece.frame_y) + ") into arena byte "
                                            + std::to_string(piece.arena_offset) + " is not within its " + std::to_string(columns) + " x "
                                            + std::to_string(rows) + " frame and the arena of " + std::to_string(arena_bytes) + " bytes");
        }
#if IRIS_SLIDE_IRIS_HTJ2K
    // Laid out here, on the caller's thread, so the device's thread only records and submits; a layout that fails leaves
    // every frame to the CPU, naming why.
    PreparedFrames prepared;
    try {
        prepared = FrameDecoder::prepare(columns, rows, frames);
    } catch (const std::runtime_error& failure) {
        done({}, video_failure(std::string("Vulkan: ") + failure.what()));
        return;
    }
    _impl->push(PendingFrames {.prepared = std::move(prepared), .done = std::move(done)});
#endif
}
} // namespace IrisSlide::VideoExt
