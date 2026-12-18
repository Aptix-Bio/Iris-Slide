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
//  semaphore its encode submission waits on, so the two queues need no host wait between them. The source picture is
//  shared by the compute and encode families (VK_SHARING_MODE_CONCURRENT) where they differ, so no ownership moves.
//
//  RTM Decode_17: a batch of HTJ2K frames queued beside the tiles is decoded on the same thread, on the compute queue,
//  into the arena (IrisSlideVideoFrames.hpp), between the tiles it submits.
//
#include "video-ext/IrisSlideVideoAv1Tiles.hpp"
#include "video-ext/IrisSlideVideoNv12.hpp"
#if IRIS_SLIDE_IRIS_HTJ2K
#include "video-ext/IrisSlideVideoFrames.hpp"
#endif
#include "IrisQueue.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

namespace IrisSlide::VideoExt {
namespace {
// D22's samples: 8 bits, as the profile's VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR states.
constexpr std::uint8_t BIT_DEPTH = 8;
// The sequence header's order hint width: AV1's usual 7 bits (libaom's default). Every tile is a key frame, so the hint
// orders no frames; it is present because enable_order_hint is set.
constexpr std::uint8_t ORDER_HINT_BITS = 7;
// A shown key frame refreshes every one of AV1's eight reference frames (AV1 specification 5.9.2).
constexpr std::uint8_t ALL_REFERENCE_FRAMES = 0xFF;
// The tiles in flight at once: enough that one tile's shader, copy and encode overlap the next ones' on the two queues
// and the host's reading of the last one (to measure on the Windows machine, OpenGpuSpeed_48.7).
constexpr std::size_t IN_FLIGHT = 4;
// A tile's encode that has not finished in a minute is a hung device: its tile fails by name in place of hanging the
// encode.
constexpr std::uint64_t FENCE_TIMEOUT_NS = 60'000'000'000ULL;
// The stream's room a tile: twice its 8-bit pixels, far above any AV1 key frame of the tile at q-index 0.
constexpr VkDeviceSize STREAM_ROOM_PER_PIXEL = 2;
constexpr std::uint32_t WORD_BYTES = 4;

// AV1's OBU header byte (AV1 specification 5.3.2): obu_type in bits 6 to 3, obu_has_size_field in bit 1.
enum class ObuType : std::uint8_t { SEQUENCE_HEADER = 1, TEMPORAL_DELIMITER = 2 };
constexpr unsigned OBU_TYPE_SHIFT = 3;
constexpr std::uint8_t OBU_TYPE_MASK = 0xF;
constexpr std::uint8_t OBU_HAS_SIZE_FIELD = 0x02;
constexpr std::uint8_t OBU_SIZE_EMPTY = 0x00;   // a temporal delimiter's obu_size: it carries no payload
/// The temporal delimiter that opens each tile's stream: its header, with a size field, and its size of 0.
constexpr std::array<std::uint8_t, 2> TEMPORAL_DELIMITER = {
    std::uint8_t(std::uint8_t(ObuType::TEMPORAL_DELIMITER) << OBU_TYPE_SHIFT | OBU_HAS_SIZE_FIELD), OBU_SIZE_EMPTY};
constexpr std::uint8_t OBU_EXTENSION_FLAG = 0x04;
// The sequence header's first byte (AV1 specification 5.5.1): seq_profile in bits 7 to 5, still_picture in bit 4,
// reduced_still_picture_header in bit 3.
constexpr std::uint8_t STILL_PICTURE_BIT = 0x10, REDUCED_STILL_PICTURE_HEADER_BIT = 0x08;
constexpr std::uint8_t LEB128_MORE = 0x80;   // a leb128 byte with more bytes after it (AV1 specification 4.10.5)
constexpr ObuType obu_type_of (std::uint8_t header) noexcept
{
    return ObuType(header >> OBU_TYPE_SHIFT & OBU_TYPE_MASK);
}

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
    std::vector<std::uint8_t> pixels;   // empty for a tile in the arena
    PixelLayout               layout = PixelLayout::RGB;
    std::uint32_t             qindex = 0;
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
void mark_still_picture (std::vector<std::uint8_t>& stream, std::size_t at)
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

[[noreturn]] void refuse (const std::string& missing)
{
    throw VideoUnavailable("Vulkan video does not start: " + missing);
}

VkImageMemoryBarrier2 image_barrier (VkImage image, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags2 src_stage,
                                     VkAccessFlags2 src_access, VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access)
{
    VkImageMemoryBarrier2 barrier {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    barrier.srcStageMask = src_stage;
    barrier.srcAccessMask = src_access;
    barrier.dstStageMask = dst_stage;
    barrier.dstAccessMask = dst_access;
    barrier.oldLayout = from;
    barrier.newLayout = to;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    return barrier;
}
} // namespace

struct Av1Tiles::Impl {
    Device              _device {DeviceUse::AV1_ENCODE};   // declared first, so every object below is destroyed before it
    Device::Impl&       _vk = _device.impl();
    std::uint32_t       _length;
    VkPhysicalDevice    _physical = _vk._device._vkb.physical_device.physical_device;
    Queue               _encode = *_vk._encode;
    // The profile every video object names: AV1 Main, 8-bit 4:2:0.
    VkVideoEncodeAV1ProfileInfoKHR _av1_profile {.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_AV1_PROFILE_INFO_KHR};
    VkVideoProfileInfoKHR          _profile {.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR};
    VkVideoProfileListInfoKHR      _profile_list {.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_LIST_INFO_KHR};
    VkVideoCapabilitiesKHR          _caps {.sType = VK_STRUCTURE_TYPE_VIDEO_CAPABILITIES_KHR};
    VkVideoEncodeCapabilitiesKHR    _encode_caps {.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_CAPABILITIES_KHR};
    VkVideoEncodeAV1CapabilitiesKHR _av1_caps {.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_AV1_CAPABILITIES_KHR};
    std::vector<std::uint32_t>      _families;   // the families sharing the source picture: compute, then encode
    // The session's memory, the session and its parameters, each destroyed before the one declared above it.
    std::vector<Allocation>     _session_memory;
    OwnedVideoSession           _session;
    OwnedVideoSessionParameters _parameters;
    std::vector<std::uint8_t>   _sequence_header;
    VkDeviceSize                _stream_room = 0;
    bool                        _is_reset = false;   // the session's first encode resets it and sets its rate control
    Nv12Pass                 _nv12 {_vk};
    OwnedDescriptorPool      _descriptor_pool;
    OwnedCommandPool         _compute_pool, _encode_pool;
    Buffer                   _arena;
#if IRIS_SLIDE_IRIS_HTJ2K
    std::unique_ptr<FrameDecoder> _frames;   // RTM Decode_17: made at the first batch of frames, on the thread
#endif

    /// One tile in flight: its pixels' upload buffer, its NV12, its source picture and reconstruction slot, its stream
    /// and query, its two command buffers, the semaphore between them and the fence after them. Each owner is destroyed
    /// before what it was made from: the owners go in reverse order of declaration, and the command buffers and the
    /// descriptor set go with their pools.
    struct Slot {
        Buffer          upload, nv12, stream;
        Image           source, dpb;
        OwnedImageView  source_view, dpb_view;
        OwnedQueryPool  query;
        OwnedSemaphore  converted;
        OwnedFence      encoded;
        VkCommandBuffer compute = VK_NULL_HANDLE, encode = VK_NULL_HANDLE;
        VkDescriptorSet set = VK_NULL_HANDLE;
        std::optional<Pending> tile;   ///< in flight while set
    };
    std::array<Slot, IN_FLIGHT> _slots;

    Iris::FIFO::Queue<Work>    _pending_tiles;
    std::atomic<std::uint64_t> _pending {0};
    std::atomic<bool>          _stopping {false};
    std::thread                _thread;   // declared last: started once everything above is made, joined first

    Impl (std::uint32_t tile_length, std::size_t arena_bytes) : _length(tile_length)
    {
        if (!is_nv12_tile_length(_length))
            throw std::invalid_argument("Vulkan video: a tile " + std::to_string(_length) + " pixels a side is not a multiple of "
                                        + std::to_string(NV12_WORKGROUP_PIXELS_ACROSS));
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
            refuse("the tile arena of " + std::to_string(arena_bytes) + " bytes is not allocated in host memory the device reads ("
                   + failure.what() + ")");
        }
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
        _av1_profile.stdProfile = STD_VIDEO_AV1_PROFILE_MAIN;
        _profile.pNext = &_av1_profile;
        _profile.videoCodecOperation = VK_VIDEO_CODEC_OPERATION_ENCODE_AV1_BIT_KHR;
        _profile.chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR;
        _profile.lumaBitDepth = _profile.chromaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
        _profile_list.profileCount = 1;
        _profile_list.pProfiles = &_profile;
        _caps.pNext = &_encode_caps;
        _encode_caps.pNext = &_av1_caps;
        const VkResult profiled = _vk._instance_table.getPhysicalDeviceVideoCapabilitiesKHR(_physical, &_profile, &_caps);
        if (profiled != VK_SUCCESS)
            refuse("the AV1 encoder refuses Main 8-bit 4:2:0 (vkGetPhysicalDeviceVideoCapabilitiesKHR: VkResult "
                   + std::to_string(int(profiled)) + ")");
        if (_caps.minCodedExtent.width > _length || _caps.minCodedExtent.height > _length || _caps.maxCodedExtent.width < _length ||
            _caps.maxCodedExtent.height < _length)
            refuse("the AV1 encoder refuses " + std::to_string(_length) + "-pixel tiles");
        if ((_encode_caps.rateControlModes & VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DISABLED_BIT_KHR) == 0)
            refuse("the AV1 encoder offers no constant q-index");
    }

    /// NV12 where the encoder takes it for @p usage; VideoUnavailable where it does not.
    VkFormat nv12_for (VkImageUsageFlags usage)
    {
        VkPhysicalDeviceVideoFormatInfoKHR info {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VIDEO_FORMAT_INFO_KHR};
        info.pNext = &_profile_list;
        info.imageUsage = usage;
        std::uint32_t count = 0;
        check(_vk._instance_table.getPhysicalDeviceVideoFormatPropertiesKHR(_physical, &info, &count, nullptr),
              "vkGetPhysicalDeviceVideoFormatPropertiesKHR");
        std::vector<VkVideoFormatPropertiesKHR> formats(count, {.sType = VK_STRUCTURE_TYPE_VIDEO_FORMAT_PROPERTIES_KHR});
        check(_vk._instance_table.getPhysicalDeviceVideoFormatPropertiesKHR(_physical, &info, &count, formats.data()),
              "vkGetPhysicalDeviceVideoFormatPropertiesKHR");
        for (const VkVideoFormatPropertiesKHR& format : formats)
            if (format.format == VK_FORMAT_G8_B8R8_2PLANE_420_UNORM) return format.format;
        refuse("the AV1 encoder takes no NV12 picture for image usage " + std::to_string(usage));
    }

    void make_session ()
    {
        // One reference slot (VUID-VkVideoSessionCreateInfoKHR-maxDpbSlots-04850: with one, one active).
        static const VkExtensionProperties header {VK_STD_VULKAN_VIDEO_CODEC_AV1_ENCODE_EXTENSION_NAME,
                                                   VK_STD_VULKAN_VIDEO_CODEC_AV1_ENCODE_SPEC_VERSION};
        VkVideoSessionCreateInfoKHR info {.sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_CREATE_INFO_KHR};
        info.queueFamilyIndex = _encode.family;
        info.pVideoProfile = &_profile;
        info.pictureFormat = nv12_for(VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        info.maxCodedExtent = {_length, _length};
        info.referencePictureFormat = nv12_for(VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR);
        info.maxDpbSlots = 1;
        info.maxActiveReferencePictures = 1;
        info.pStdHeaderVersion = &header;
        VkVideoSessionKHR session = VK_NULL_HANDLE;
        check(_vk._table.createVideoSessionKHR(&info, nullptr, &session), "vkCreateVideoSessionKHR");
        _session = OwnedVideoSession(_vk._table, session);
        std::uint32_t count = 0;
        check(_vk._table.getVideoSessionMemoryRequirementsKHR(session, &count, nullptr), "vkGetVideoSessionMemoryRequirementsKHR");
        std::vector<VkVideoSessionMemoryRequirementsKHR> needs(count, {.sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_MEMORY_REQUIREMENTS_KHR});
        check(_vk._table.getVideoSessionMemoryRequirementsKHR(session, &count, needs.data()), "vkGetVideoSessionMemoryRequirementsKHR");
        std::vector<VkBindVideoSessionMemoryInfoKHR> binds;
        for (const VkVideoSessionMemoryRequirementsKHR& need : needs) {
            _session_memory.emplace_back(_vk._allocator.get(), need.memoryRequirements);
            VkBindVideoSessionMemoryInfoKHR bind {.sType = VK_STRUCTURE_TYPE_BIND_VIDEO_SESSION_MEMORY_INFO_KHR};
            bind.memoryBindIndex = need.memoryBindIndex;
            bind.memory = _session_memory.back().memory();
            bind.memoryOffset = _session_memory.back().offset();
            bind.memorySize = need.memoryRequirements.size;
            binds.push_back(bind);
        }
        check(_vk._table.bindVideoSessionMemoryKHR(session, std::uint32_t(binds.size()), binds.data()), "vkBindVideoSessionMemoryKHR");
    }

    void make_parameters ()
    {
        // D22's sequence header: Main, 8-bit 4:2:0, BT.601 matrix at full range, and for a tile of one plane the full
        // still-picture header (still_picture 1, reduced_still_picture_header 0), which every decoder reads.
        StdVideoAV1ColorConfig color {};
        color.flags.color_range = 1;
        color.flags.color_description_present_flag = 1;
        color.BitDepth = BIT_DEPTH;
        color.subsampling_x = color.subsampling_y = 1;
        color.color_primaries = STD_VIDEO_AV1_COLOR_PRIMARIES_UNSPECIFIED;
        color.transfer_characteristics = STD_VIDEO_AV1_TRANSFER_CHARACTERISTICS_UNSPECIFIED;
        color.matrix_coefficients = STD_VIDEO_AV1_MATRIX_COEFFICIENTS_BT_601;
        StdVideoAV1SequenceHeader sequence {};
        sequence.flags.still_picture = 1;
        sequence.flags.reduced_still_picture_header = 0;
        sequence.flags.enable_filter_intra = 1;
        sequence.flags.enable_intra_edge_filter = 1;
        sequence.flags.enable_cdef = 1;
        sequence.flags.enable_order_hint = 1;
        sequence.seq_profile = STD_VIDEO_AV1_PROFILE_MAIN;
        std::uint8_t bits = 1;
        while ((1U << bits) < _length) ++bits;
        sequence.frame_width_bits_minus_1 = sequence.frame_height_bits_minus_1 = std::uint8_t(bits - 1);
        sequence.max_frame_width_minus_1 = sequence.max_frame_height_minus_1 = std::uint16_t(_length - 1);
        sequence.order_hint_bits_minus_1 = ORDER_HINT_BITS - 1;
        sequence.pColorConfig = &color;
        VkVideoEncodeAV1SessionParametersCreateInfoKHR av1 {.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_AV1_SESSION_PARAMETERS_CREATE_INFO_KHR};
        av1.pStdSequenceHeader = &sequence;
        VkVideoSessionParametersCreateInfoKHR info {.sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_PARAMETERS_CREATE_INFO_KHR};
        info.pNext = &av1;
        info.videoSession = _session.get();
        VkVideoSessionParametersKHR parameters = VK_NULL_HANDLE;
        check(_vk._table.createVideoSessionParametersKHR(&info, nullptr, &parameters), "vkCreateVideoSessionParametersKHR");
        _parameters = OwnedVideoSessionParameters(_vk._table, parameters);
        VkVideoEncodeSessionParametersGetInfoKHR get {.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_SESSION_PARAMETERS_GET_INFO_KHR};
        get.videoSessionParameters = parameters;
        std::size_t size = 0;
        check(_vk._table.getEncodedVideoSessionParametersKHR(&get, nullptr, &size, nullptr), "vkGetEncodedVideoSessionParametersKHR");
        _sequence_header.resize(size);
        check(_vk._table.getEncodedVideoSessionParametersKHR(&get, nullptr, &size, _sequence_header.data()),
              "vkGetEncodedVideoSessionParametersKHR");
        const VkDeviceSize align = std::max(_caps.minBitstreamBufferOffsetAlignment, _caps.minBitstreamBufferSizeAlignment);
        _stream_room = (VkDeviceSize {_length} * _length * STREAM_ROOM_PER_PIXEL + align - 1) / align * align;
    }

    void make_pools ()
    {
        const VkDescriptorPoolSize sizes {.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = Nv12Pass::BUFFERS * IN_FLIGHT};
        const VkDescriptorPoolCreateInfo descriptors {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                                      .maxSets = IN_FLIGHT, .poolSizeCount = 1, .pPoolSizes = &sizes};
        VkDescriptorPool descriptor_pool = VK_NULL_HANDLE;
        check(_vk._table.createDescriptorPool(&descriptors, nullptr, &descriptor_pool), "vkCreateDescriptorPool");
        _descriptor_pool = OwnedDescriptorPool(_vk._table, descriptor_pool);
        for (const auto& [owned, family] : {std::pair {&_compute_pool, _vk._compute.family}, std::pair {&_encode_pool, _encode.family}}) {
            const VkCommandPoolCreateInfo info {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                                .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = family};
            VkCommandPool pool = VK_NULL_HANDLE;
            check(_vk._table.createCommandPool(&info, nullptr, &pool), "vkCreateCommandPool");
            *owned = OwnedCommandPool(_vk._table, pool);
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
        VkImageView view = VK_NULL_HANDLE;
        check(_vk._table.createImageView(&info, nullptr, &view), "vkCreateImageView");
        return {_vk._table, view};
    }

    void make_slot (Slot& slot)
    {
        const VmaAllocator allocator = _vk._allocator.get();
        const VkDeviceSize pixels = VkDeviceSize {_length} * _length;
        slot.upload = Buffer(allocator, pixels * std::uint8_t(PixelLayout::RGBA), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, Memory::HOST_WRITTEN);
        slot.nv12 = Buffer(allocator, nv12_bytes(_length), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                           Memory::DEVICE_LOCAL);
        // The host reads each tile's stream once, so host-cached memory, which VMA gives random host access.
        slot.stream = Buffer(allocator, _stream_room, VK_BUFFER_USAGE_VIDEO_ENCODE_DST_BIT_KHR, Memory::HOST_RANDOM, &_profile_list);
        VkImageCreateInfo image {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        image.pNext = &_profile_list;
        image.imageType = VK_IMAGE_TYPE_2D;
        image.format = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
        image.extent = {_length, _length, 1};
        image.mipLevels = image.arrayLayers = 1;
        image.samples = VK_SAMPLE_COUNT_1_BIT;
        image.tiling = VK_IMAGE_TILING_OPTIMAL;
        image.usage = VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        image.sharingMode = _families.size() > 1 ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE;
        image.queueFamilyIndexCount = std::uint32_t(_families.size());
        image.pQueueFamilyIndices = _families.data();
        image.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        slot.source = Image(allocator, image);
        image.usage = VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR;
        image.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        image.queueFamilyIndexCount = 0;
        image.pQueueFamilyIndices = nullptr;
        slot.dpb = Image(allocator, image);
        slot.source_view = view_of(slot.source);
        slot.dpb_view = view_of(slot.dpb);
        VkQueryPoolVideoEncodeFeedbackCreateInfoKHR feedback {.sType = VK_STRUCTURE_TYPE_QUERY_POOL_VIDEO_ENCODE_FEEDBACK_CREATE_INFO_KHR};
        feedback.pNext = &_profile;
        feedback.encodeFeedbackFlags = VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_BUFFER_OFFSET_BIT_KHR | VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_BYTES_WRITTEN_BIT_KHR;
        const VkQueryPoolCreateInfo query {.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .pNext = &feedback,
                                           .queryType = VK_QUERY_TYPE_VIDEO_ENCODE_FEEDBACK_KHR, .queryCount = 1};
        VkQueryPool pool = VK_NULL_HANDLE;
        check(_vk._table.createQueryPool(&query, nullptr, &pool), "vkCreateQueryPool");
        slot.query = OwnedQueryPool(_vk._table, pool);
        const VkSemaphoreCreateInfo semaphore {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VkSemaphore converted = VK_NULL_HANDLE;
        check(_vk._table.createSemaphore(&semaphore, nullptr, &converted), "vkCreateSemaphore");
        slot.converted = OwnedSemaphore(_vk._table, converted);
        const VkFenceCreateInfo fence {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        VkFence encoded = VK_NULL_HANDLE;
        check(_vk._table.createFence(&fence, nullptr, &encoded), "vkCreateFence");
        slot.encoded = OwnedFence(_vk._table, encoded);
        slot.compute = command_buffer(_compute_pool);
        slot.encode = command_buffer(_encode_pool);
        const VkDescriptorSetLayout set_layout = _nv12.set_layout();
        const VkDescriptorSetAllocateInfo set {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                               .descriptorPool = _descriptor_pool.get(), .descriptorSetCount = 1, .pSetLayouts = &set_layout};
        check(_vk._table.allocateDescriptorSets(&set, &slot.set), "vkAllocateDescriptorSets");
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
            if (std::holds_alternative<PendingFrames>(*work)) std::get<PendingFrames>(*work).done({}, RELEASED);
            else std::get<Pending>(*work).done({}, RELEASED);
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
            _frames->pump(_arena);
        } catch (const std::exception& error) {
            if (frames.done) frames.done({}, std::string("Vulkan: ") + error.what());
        }
#else
        frames.done({}, "this build decodes no frames on the device");
#endif
    }
    void pump_frames () noexcept
    {
#if IRIS_SLIDE_IRIS_HTJ2K
        if (_frames) _frames->pump(_arena);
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
        _frames->wait(_arena, FRAMES_WAIT_NS);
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
        if (tile.pixels.empty()) {
            const VkDeviceSize bytes = VkDeviceSize {_length} * _length * std::uint8_t(tile.layout);
            _arena.flush(tile.offset, bytes);
            return {_arena.get(), tile.offset};
        }
        std::memcpy(slot.upload.mapped(), tile.pixels.data(), tile.pixels.size());
        slot.upload.flush(0, tile.pixels.size());
        return {slot.upload.get(), 0};
    }

    void record_conversion (Slot& slot, VkBuffer source, VkDeviceSize source_offset)
    {
        const vkb::DispatchTable& vk = _vk._table;
        const VkCommandBufferBeginInfo begin {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                              .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        check(vk.resetCommandBuffer(slot.compute, 0), "vkResetCommandBuffer");
        check(vk.beginCommandBuffer(slot.compute, &begin), "vkBeginCommandBuffer");
        _nv12.record(slot.compute, slot.set, source, source_offset, slot.tile->layout, slot.nv12.get(), _length);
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
        const VkDeviceSize luma = VkDeviceSize {_length} * _length;
        std::array<VkBufferImageCopy, 2> planes {};
        planes[0].imageSubresource = {VK_IMAGE_ASPECT_PLANE_0_BIT, 0, 0, 1};
        planes[0].imageExtent = {_length, _length, 1};
        planes[1].bufferOffset = luma;
        planes[1].imageSubresource = {VK_IMAGE_ASPECT_PLANE_1_BIT, 0, 0, 1};
        planes[1].imageExtent = {_length / 2, _length / 2, 1};
        vk.cmdCopyBufferToImage(slot.compute, slot.nv12.get(), slot.source.get(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                std::uint32_t(planes.size()), planes.data());
        check(vk.endCommandBuffer(slot.compute), "vkEndCommandBuffer");
    }

    void record_encode (Slot& slot)
    {
        const vkb::DispatchTable& vk = _vk._table;
        const VkCommandBufferBeginInfo begin {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                              .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        check(vk.resetCommandBuffer(slot.encode, 0), "vkResetCommandBuffer");
        check(vk.beginCommandBuffer(slot.encode, &begin), "vkBeginCommandBuffer");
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
        VkVideoPictureResourceInfoKHR dpb {.sType = VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR};
        dpb.codedExtent = {_length, _length};
        dpb.imageViewBinding = slot.dpb_view.get();
        VkVideoReferenceSlotInfoKHR bound {.sType = VK_STRUCTURE_TYPE_VIDEO_REFERENCE_SLOT_INFO_KHR};
        bound.slotIndex = -1;
        bound.pPictureResource = &dpb;
        VkVideoEncodeRateControlInfoKHR rate {.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_RATE_CONTROL_INFO_KHR};
        rate.rateControlMode = VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DISABLED_BIT_KHR;
        VkVideoBeginCodingInfoKHR coding {.sType = VK_STRUCTURE_TYPE_VIDEO_BEGIN_CODING_INFO_KHR};
        coding.pNext = _is_reset ? &rate : nullptr;
        coding.videoSession = _session.get();
        coding.videoSessionParameters = _parameters.get();
        coding.referenceSlotCount = 1;
        coding.pReferenceSlots = &bound;
        vk.cmdBeginVideoCodingKHR(slot.encode, &coding);
        if (!_is_reset) {   // the session's first use: reset, then a constant q-index; submit() marks it reset once submitted
            VkVideoCodingControlInfoKHR control {.sType = VK_STRUCTURE_TYPE_VIDEO_CODING_CONTROL_INFO_KHR};
            control.pNext = &rate;
            control.flags = VK_VIDEO_CODING_CONTROL_RESET_BIT_KHR | VK_VIDEO_CODING_CONTROL_ENCODE_RATE_CONTROL_BIT_KHR;
            vk.cmdControlVideoCodingKHR(slot.encode, &control);
        }
        const std::uint32_t qindex = std::clamp(slot.tile->qindex, _av1_caps.minQIndex, _av1_caps.maxQIndex);
        StdVideoAV1Quantization quantization {};
        quantization.base_q_idx = std::uint8_t(qindex);
        StdVideoEncodeAV1PictureInfo std_picture {};
        std_picture.flags.error_resilient_mode = 1;
        std_picture.flags.show_frame = 1;
        std_picture.frame_type = STD_VIDEO_AV1_FRAME_TYPE_KEY;
        std_picture.primary_ref_frame = STD_VIDEO_AV1_PRIMARY_REF_NONE;
        std_picture.refresh_frame_flags = ALL_REFERENCE_FRAMES;
        std_picture.render_width_minus_1 = std_picture.render_height_minus_1 = std::uint16_t(_length - 1);
        std_picture.TxMode = STD_VIDEO_AV1_TX_MODE_SELECT;
        std_picture.pQuantization = &quantization;
        VkVideoEncodeAV1PictureInfoKHR av1_picture {.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_AV1_PICTURE_INFO_KHR};
        av1_picture.predictionMode = VK_VIDEO_ENCODE_AV1_PREDICTION_MODE_INTRA_ONLY_KHR;
        av1_picture.rateControlGroup = VK_VIDEO_ENCODE_AV1_RATE_CONTROL_GROUP_INTRA_KHR;
        av1_picture.constantQIndex = qindex;
        av1_picture.pStdPictureInfo = &std_picture;
        for (std::int32_t& reference : av1_picture.referenceNameSlotIndices) reference = -1;
        StdVideoEncodeAV1ReferenceInfo reference_info {};
        reference_info.frame_type = STD_VIDEO_AV1_FRAME_TYPE_KEY;
        VkVideoEncodeAV1DpbSlotInfoKHR dpb_info {.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_AV1_DPB_SLOT_INFO_KHR};
        dpb_info.pStdReferenceInfo = &reference_info;
        VkVideoReferenceSlotInfoKHR setup {.sType = VK_STRUCTURE_TYPE_VIDEO_REFERENCE_SLOT_INFO_KHR};
        setup.pNext = &dpb_info;
        setup.slotIndex = 0;
        setup.pPictureResource = &dpb;
        VkVideoEncodeInfoKHR encode {.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_INFO_KHR};
        encode.pNext = &av1_picture;
        encode.dstBuffer = slot.stream.get();
        encode.dstBufferRange = _stream_room;
        encode.srcPictureResource.sType = VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR;
        encode.srcPictureResource.codedExtent = {_length, _length};
        encode.srcPictureResource.imageViewBinding = slot.source_view.get();
        encode.pSetupReferenceSlot = &setup;
        vk.cmdBeginQuery(slot.encode, slot.query.get(), 0, 0);
        vk.cmdEncodeVideoKHR(slot.encode, &encode);
        vk.cmdEndQuery(slot.encode, slot.query.get(), 0);
        const VkVideoEndCodingInfoKHR end {.sType = VK_STRUCTURE_TYPE_VIDEO_END_CODING_INFO_KHR};
        vk.cmdEndVideoCodingKHR(slot.encode, &end);
        check(vk.endCommandBuffer(slot.encode), "vkEndCommandBuffer");
    }

    void submit (Slot& slot) noexcept
    {
        bool is_converting = false;   // the compute submission is in flight, signaling the slot's semaphore
        try {
            const auto [source, source_offset] = source_of(slot);
            record_conversion(slot, source, source_offset);
            record_encode(slot);
            const vkb::DispatchTable& vk = _vk._table;
            const VkCommandBufferSubmitInfo compute {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = slot.compute};
            const VkSemaphoreSubmitInfo converted {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = slot.converted.get(),
                                                   .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
            const VkSubmitInfo2 convert {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .commandBufferInfoCount = 1, .pCommandBufferInfos = &compute,
                                         .signalSemaphoreInfoCount = 1, .pSignalSemaphoreInfos = &converted};
            check(vk.queueSubmit2(_vk._compute.queue, 1, &convert, VK_NULL_HANDLE), "vkQueueSubmit2 (the tile's NV12)");
            is_converting = true;
            const VkCommandBufferSubmitInfo encoding {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = slot.encode};
            const VkSubmitInfo2 encode {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .waitSemaphoreInfoCount = 1, .pWaitSemaphoreInfos = &converted,
                                        .commandBufferInfoCount = 1, .pCommandBufferInfos = &encoding};
            check(vk.queueSubmit2(_encode.queue, 1, &encode, slot.encoded.get()), "vkQueueSubmit2 (the tile's encode)");
            _is_reset = true;
        } catch (const std::exception& error) {
            std::string why = std::string("Vulkan video: ") + error.what();
            if (is_converting) why += settled(slot);
            Pending tile = std::move(*slot.tile);
            slot.tile.reset();
            tile.done({}, why);
        }
    }

    /// After a conversion submitted with no encode to wait on it: the compute queue drained, so the tile's pixels are no
    /// longer read and its completion may let them go, and the slot given a fresh semaphore, since the old one is left
    /// signaled with no wait to unsignal it. Returns what failed, or nothing.
    std::string settled (Slot& slot) noexcept
    {
        try {
            check(_vk._table.queueWaitIdle(_vk._compute.queue), "vkQueueWaitIdle (the compute queue)");
            const VkSemaphoreCreateInfo info {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
            VkSemaphore converted = VK_NULL_HANDLE;
            check(_vk._table.createSemaphore(&info, nullptr, &converted), "vkCreateSemaphore");
            slot.converted = OwnedSemaphore(_vk._table, converted);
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
            const VkFence fence = slot.encoded.get();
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
            // the frame is read once, from the memory the encode wrote.
            std::vector<std::uint8_t> stream;
            stream.reserve(TEMPORAL_DELIMITER.size() + _sequence_header.size() + bytes);
            const bool has_delimiter = bytes >= TEMPORAL_DELIMITER.size() && std::equal(TEMPORAL_DELIMITER.begin(), TEMPORAL_DELIMITER.end(), frame);
            if (!has_delimiter) stream.insert(stream.end(), TEMPORAL_DELIMITER.begin(), TEMPORAL_DELIMITER.end());
            const std::size_t first_obu = has_delimiter ? TEMPORAL_DELIMITER.size() : 0;
            if (first_obu >= bytes) throw std::runtime_error("the encode wrote a temporal delimiter and no frame");
            if (obu_type_of(frame[first_obu]) != ObuType::SEQUENCE_HEADER) stream.insert(stream.end(), _sequence_header.begin(), _sequence_header.end());
            stream.insert(stream.end(), frame, frame + bytes);
            mark_still_picture(stream, TEMPORAL_DELIMITER.size());   // the sequence header follows the delimiter
            tile.done(std::move(stream), {});
        } catch (const std::exception& error) {
            tile.done({}, std::string("Vulkan video: ") + error.what());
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
/// The encoder made, any failure while it starts being Vulkan video not starting on this machine (a driver whose session,
/// memory or parameters fail), so the encoder passes to libaom naming it (OpenGpuFallback_48.11). A refusal of the
/// caller's arguments stays std::invalid_argument.
template <class Impl>
std::unique_ptr<Impl> started (std::uint32_t tile_length, std::size_t arena_bytes)
{
    try {
        return std::make_unique<Impl>(tile_length, arena_bytes);
    } catch (const VideoUnavailable&) {
        throw;
    } catch (const std::invalid_argument&) {
        throw;
    } catch (const std::runtime_error& failure) {
        refuse(failure.what());
    }
}
} // namespace

Av1Tiles::Av1Tiles (std::uint32_t tile_length, std::size_t arena_bytes) : _impl(started<Impl>(tile_length, arena_bytes)) {}
Av1Tiles::~Av1Tiles () = default;

std::span<std::uint8_t> Av1Tiles::arena () const noexcept
{
    return {_impl->_arena.mapped(), std::size_t(_impl->_arena.bytes())};
}

void Av1Tiles::encode_arena (std::size_t offset, PixelLayout layout, std::uint32_t qindex, Av1TileDone done)
{
    const std::size_t bytes = std::size_t {_impl->_length} * _impl->_length * std::uint8_t(layout);
    if (offset % WORD_BYTES != 0 || offset > _impl->_arena.bytes() || _impl->_arena.bytes() - offset < bytes)
        throw std::invalid_argument("Vulkan video: a tile of " + std::to_string(bytes) + " bytes at offset " + std::to_string(offset)
                                    + " is not wholly and word-aligned in the arena of " + std::to_string(_impl->_arena.bytes()) + " bytes");
    _impl->push(Pending {.offset = offset, .layout = layout, .qindex = qindex, .done = std::move(done)});
}

void Av1Tiles::encode_pixels (std::span<const std::uint8_t> pixels, PixelLayout layout, std::uint32_t qindex, Av1TileDone done)
{
    const std::size_t bytes = std::size_t {_impl->_length} * _impl->_length * std::uint8_t(layout);
    if (pixels.size() < bytes)
        throw std::invalid_argument("Vulkan video: a tile takes " + std::to_string(bytes) + " bytes, not " + std::to_string(pixels.size()));
    _impl->push(Pending {.pixels = std::vector<std::uint8_t>(pixels.begin(), pixels.begin() + std::ptrdiff_t(bytes)), .layout = layout,
                         .qindex = qindex, .done = std::move(done)});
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
            const std::size_t row_bytes = std::size_t {piece.width} * std::uint8_t(PixelLayout::RGB);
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
        done({}, std::string("Vulkan: ") + failure.what());
        return;
    }
    _impl->push(PendingFrames {.prepared = std::move(prepared), .done = std::move(done)});
#endif
}
} // namespace IrisSlide::VideoExt
