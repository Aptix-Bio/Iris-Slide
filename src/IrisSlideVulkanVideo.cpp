//
//  IrisSlideVulkanVideo.cpp
//  RTM Encode_38
//
//  The minimal open AV1 encode through VK_KHR_video_encode_av1 (IrisSlideVulkanVideo.hpp): one session on one queue that
//  encodes and transfers, a tile a submission, two submissions in flight. Each tile is one key frame at a constant
//  q-index, 8-bit 4:2:0, BT.601 matrix at full range (D22); its stream is a temporal delimiter, the session's sequence
//  header and the frame. Learned on NVIDIA (driver 610.88, 2026-12-12) and kept here: one encode a video-coding scope,
//  and a reference slot needs maxActiveReferencePictures of 1.
//
//  Threads: encode() pushes the tile on Iris::FIFO::Queue and wakes the encoder's thread (one increment and notify);
//  that thread owns every Vulkan object and waits only on its own fences, or, with nothing to do, on `_pending`.
//
#include "IrisSlideVulkanVideo.hpp"
#include "IrisSlideVulkanOwned.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <thread>
#include <vector>

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include "IrisQueue.hpp"
#include "IrisSlideGpuDevice.hpp"

namespace IrisSlide::VulkanVideo {
namespace {
#define IRIS_VV_INSTANCE(X)                                                                                            \
    X(vkGetPhysicalDeviceProperties) X(vkGetPhysicalDeviceVideoCapabilitiesKHR)                                       \
    X(vkGetPhysicalDeviceVideoFormatPropertiesKHR) X(vkGetPhysicalDeviceMemoryProperties) X(vkGetDeviceProcAddr)
#define IRIS_VV_DEVICE(X)                                                                                              \
    X(vkCreateVideoSessionKHR) X(vkDestroyVideoSessionKHR)                     \
    X(vkGetVideoSessionMemoryRequirementsKHR) X(vkBindVideoSessionMemoryKHR) X(vkCreateVideoSessionParametersKHR)     \
    X(vkDestroyVideoSessionParametersKHR) X(vkGetEncodedVideoSessionParametersKHR) X(vkAllocateMemory)                \
    X(vkFreeMemory) X(vkMapMemory) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements)               \
    X(vkBindBufferMemory) X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements) X(vkBindImageMemory)     \
    X(vkCreateImageView) X(vkDestroyImageView) X(vkCreateCommandPool) X(vkDestroyCommandPool)                         \
    X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkResetCommandBuffer)                 \
    X(vkCmdPipelineBarrier2) X(vkCmdCopyBufferToImage) X(vkCmdBeginVideoCodingKHR) X(vkCmdEndVideoCodingKHR)          \
    X(vkCmdControlVideoCodingKHR) X(vkCmdEncodeVideoKHR) X(vkCreateQueryPool) X(vkDestroyQueryPool)                   \
    X(vkCmdResetQueryPool) X(vkCmdBeginQuery) X(vkCmdEndQuery) X(vkGetQueryPoolResults) X(vkCreateFence)              \
    X(vkDestroyFence) X(vkWaitForFences) X(vkResetFences) X(vkQueueSubmit2) X(vkDeviceWaitIdle)

struct Vk {
#define IRIS_VV_DECLARE(name) PFN_##name name = nullptr;
    IRIS_VV_INSTANCE(IRIS_VV_DECLARE) IRIS_VV_DEVICE(IRIS_VV_DECLARE)
#undef IRIS_VV_DECLARE
    PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr = nullptr;
};

void vk_check (VkResult result, const char* what)
{
    if (result != VK_SUCCESS) throw std::runtime_error(std::string("Vulkan video: ") + what + " failed with VkResult " + std::to_string(int(result)));
}

// D22's samples: 8 bits, as the profile's VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR states.
constexpr std::uint8_t BIT_DEPTH = 8;
// The sequence header's order hint width: AV1's usual 7 bits (libaom's default). Every tile is a key frame, so the
// hint orders no frames; it is present because enable_order_hint is set.
constexpr std::uint8_t ORDER_HINT_BITS = 7;
// A shown key frame refreshes every one of AV1's eight reference frames: its uncompressed header takes
// refresh_frame_flags as allFrames (AV1 specification 5.9.2).
constexpr std::uint8_t ALL_REFERENCE_FRAMES = 0xFF;

// AV1's OBU header byte (AV1 specification 5.3.2): obu_type in bits 6 to 3, obu_has_size_field in bit 1.
enum class ObuType : std::uint8_t { SEQUENCE_HEADER = 1, TEMPORAL_DELIMITER = 2 };
constexpr unsigned OBU_TYPE_SHIFT = 3;
constexpr std::uint8_t OBU_TYPE_MASK = 0xF;
constexpr std::uint8_t OBU_HAS_SIZE_FIELD = 0x02;
constexpr std::uint8_t OBU_SIZE_EMPTY = 0x00;   // a temporal delimiter's obu_size: it carries no payload
/// The temporal delimiter that opens each tile's stream: its header, with a size field, and its size of 0.
constexpr std::array<std::uint8_t, 2> TEMPORAL_DELIMITER = {
    std::uint8_t(std::uint8_t(ObuType::TEMPORAL_DELIMITER) << OBU_TYPE_SHIFT | OBU_HAS_SIZE_FIELD), OBU_SIZE_EMPTY};
/// The obu_type of the OBU whose header byte is @p header.
constexpr ObuType obu_type_of (std::uint8_t header) noexcept
{
    return ObuType(header >> OBU_TYPE_SHIFT & OBU_TYPE_MASK);
}

struct Pending {
    std::vector<std::uint8_t> nv12;
    std::uint32_t             qindex = 0;
    Av1TileDone               done;
};
} // namespace

struct Av1Encoder::Impl {
    static constexpr int IN_FLIGHT = 2;
    std::uint32_t length;
    std::shared_ptr<GpuDevice_t> gpu;   // RTM Encode_37: the device whose encode queue this drives, held while it lives
    Vk vk;
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    std::uint32_t family = 0;
    VkQueue queue = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties memory {};
    VkVideoEncodeAV1ProfileInfoKHR av1_profile {VK_STRUCTURE_TYPE_VIDEO_ENCODE_AV1_PROFILE_INFO_KHR};
    VkVideoProfileInfoKHR profile {VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR};
    VkVideoProfileListInfoKHR profile_list {VK_STRUCTURE_TYPE_VIDEO_PROFILE_LIST_INFO_KHR};
    VkVideoCapabilitiesKHR caps {VK_STRUCTURE_TYPE_VIDEO_CAPABILITIES_KHR};
    VkVideoEncodeCapabilitiesKHR encode_caps {VK_STRUCTURE_TYPE_VIDEO_ENCODE_CAPABILITIES_KHR};
    VkVideoEncodeAV1CapabilitiesKHR av1_caps {VK_STRUCTURE_TYPE_VIDEO_ENCODE_AV1_CAPABILITIES_KHR};
    // The encoder's own objects are each held by an Owned (IrisSlideVulkanOwned.hpp), destroyed through the Impl,
    // whose table and device are declared before every owner, so they outlive them.
    template <class Handle>
    using Owned = VulkanOwned<Impl, Handle>;
    void destroy (VkBuffer handle) const noexcept { vk.vkDestroyBuffer(device, handle, nullptr); }
    void destroy (VkDeviceMemory handle) const noexcept { vk.vkFreeMemory(device, handle, nullptr); }
    void destroy (VkImage handle) const noexcept { vk.vkDestroyImage(device, handle, nullptr); }
    void destroy (VkImageView handle) const noexcept { vk.vkDestroyImageView(device, handle, nullptr); }
    void destroy (VkQueryPool handle) const noexcept { vk.vkDestroyQueryPool(device, handle, nullptr); }
    void destroy (VkFence handle) const noexcept { vk.vkDestroyFence(device, handle, nullptr); }
    void destroy (VkCommandPool handle) const noexcept { vk.vkDestroyCommandPool(device, handle, nullptr); }
    void destroy (VkVideoSessionKHR handle) const noexcept { vk.vkDestroyVideoSessionKHR(device, handle, nullptr); }
    void destroy (VkVideoSessionParametersKHR handle) const noexcept { vk.vkDestroyVideoSessionParametersKHR(device, handle, nullptr); }

    /// One submission's objects: the tile's NV12 staging, its source picture, the reconstruction slot, its bitstream and query.
    /// Each object goes before the memory it is bound to and each view before its image: the owners go in reverse order of
    /// declaration. The command buffer is freed with the command pool.
    struct Slot {
        Owned<VkDeviceMemory> staging_memory, bitstream_memory, source_memory, dpb_memory;
        Owned<VkBuffer>       staging, bitstream;
        Owned<VkImage>        source, dpb;
        Owned<VkImageView>    source_view, dpb_view;
        Owned<VkQueryPool>    query;
        Owned<VkFence>        fence;
        std::uint8_t*         staging_map = nullptr;     // mapped for the memory's life
        std::uint8_t*         bitstream_map = nullptr;
        VkCommandBuffer       command = VK_NULL_HANDLE;
        std::optional<Pending> tile;   ///< in flight while set
    };

    std::vector<std::uint8_t> sequence_header;
    VkDeviceSize tile_room = 0;
    bool is_reset = false;
    // The encoder's own objects, each freed by its owner after ~Impl has waited for the device, in reverse order of
    // declaration: the slots, the session's parameters, the session, its memory and the command pool. The device and
    // the instance are the GpuDevice's, held by `gpu` until they have gone.
    Owned<VkCommandPool> pool;
    std::vector<Owned<VkDeviceMemory>> session_memory;
    Owned<VkVideoSessionKHR> session;
    Owned<VkVideoSessionParametersKHR> parameters;
    std::array<Slot, IN_FLIGHT> slots;
    Iris::FIFO::Queue<Pending> pending_tiles;
    std::atomic<std::uint64_t> pending {0};
    std::atomic<bool> stopping {false};
    std::thread thread;

    Impl (std::uint32_t tile_length, std::shared_ptr<GpuDevice_t> device) : length(tile_length), gpu(std::move(device))
    {
        create();
        for (Slot& slot : slots) create_slot(slot);
        thread = std::thread([this] { run(); });
    }

    ~Impl ()
    {
        stopping.store(true);
        pending.fetch_add(1);
        pending.notify_one();
        if (thread.joinable()) thread.join();
        if (device) vk.vkDeviceWaitIdle(device);   // then the owners free the encoder's objects
    }

    /// Memory for `needs` of a type with every flag of `required`, of one with `preferred` too where the device has one
    /// (memory_type_of); a failed allocation throws with Vulkan's code.
    Owned<VkDeviceMemory> allocate (VkMemoryRequirements needs, VkMemoryPropertyFlags required, VkMemoryPropertyFlags preferred = 0)
    {
        const std::optional<std::uint32_t> type = memory_type_of(memory, needs.memoryTypeBits, required, preferred);
        if (!type.has_value())
            throw std::runtime_error("Vulkan video: no memory type with properties " + std::to_string(required) + " among the allowed types " +
                                     std::to_string(needs.memoryTypeBits));
        VkMemoryAllocateInfo info {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        info.allocationSize = needs.size;
        info.memoryTypeIndex = *type;
        Owned<VkDeviceMemory> made;
        vk_check(vk.vkAllocateMemory(device, &info, nullptr, made.out(*this)), "vkAllocateMemory");
        return made;
    }

    VkFormat nv12_for (VkImageUsageFlags usage)
    {
        VkPhysicalDeviceVideoFormatInfoKHR info {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VIDEO_FORMAT_INFO_KHR};
        info.pNext = &profile_list;
        info.imageUsage = usage;
        std::uint32_t count = 0;
        vk_check(vk.vkGetPhysicalDeviceVideoFormatPropertiesKHR(physical, &info, &count, nullptr), "vkGetPhysicalDeviceVideoFormatPropertiesKHR");
        std::vector<VkVideoFormatPropertiesKHR> formats(count, {VK_STRUCTURE_TYPE_VIDEO_FORMAT_PROPERTIES_KHR});
        vk_check(vk.vkGetPhysicalDeviceVideoFormatPropertiesKHR(physical, &info, &count, formats.data()), "vkGetPhysicalDeviceVideoFormatPropertiesKHR");
        for (const auto& format : formats)
            if (format.format == VK_FORMAT_G8_B8R8_2PLANE_420_UNORM) return format.format;
        throw std::runtime_error("Vulkan video: the AV1 encoder takes no NV12 image for usage " + std::to_string(usage));
    }

    void create ()
    {
        // RTM Encode_37: the open build's one device, made with encodes_av1, lends its objects; nothing is made here
        // but this encoder's own.
        const GpuDevice_t::LentVulkan lent = gpu ? gpu->lent() : GpuDevice_t::LentVulkan{};
        if (!lent.device) throw std::runtime_error("Vulkan video: the device was made without an AV1 encode queue");
        vk.vkGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(lent.get_instance_proc_addr);
        instance = static_cast<VkInstance>(lent.instance);
#define IRIS_VV_LOAD_INSTANCE(name) vk.name = reinterpret_cast<PFN_##name>(vk.vkGetInstanceProcAddr(instance, #name));
        IRIS_VV_INSTANCE(IRIS_VV_LOAD_INSTANCE)
#undef IRIS_VV_LOAD_INSTANCE
        av1_profile.stdProfile = STD_VIDEO_AV1_PROFILE_MAIN;
        profile.pNext = &av1_profile;
        profile.videoCodecOperation = VK_VIDEO_CODEC_OPERATION_ENCODE_AV1_BIT_KHR;
        profile.chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR;
        profile.lumaBitDepth = profile.chromaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
        profile_list.profileCount = 1;
        profile_list.pProfiles = &profile;
        physical = static_cast<VkPhysicalDevice>(lent.physical_device);
        family = lent.encode_family;
        VkPhysicalDeviceProperties device_properties {};
        vk.vkGetPhysicalDeviceProperties(physical, &device_properties);
        vk.vkGetPhysicalDeviceMemoryProperties(physical, &memory);
        caps.pNext = &encode_caps;
        encode_caps.pNext = &av1_caps;
        vk_check(vk.vkGetPhysicalDeviceVideoCapabilitiesKHR(physical, &profile, &caps), "vkGetPhysicalDeviceVideoCapabilitiesKHR");
        if (caps.minCodedExtent.width > length || caps.minCodedExtent.height > length || caps.maxCodedExtent.width < length ||
            caps.maxCodedExtent.height < length)
            throw std::runtime_error("Vulkan video: the AV1 encoder refuses " + std::to_string(length) + "-pixel tiles");
        if (!(encode_caps.rateControlModes & VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DISABLED_BIT_KHR))
            throw std::runtime_error("Vulkan video: the AV1 encoder offers no constant q-index");
        device = static_cast<VkDevice>(lent.device);
#define IRIS_VV_LOAD_DEVICE(name) vk.name = reinterpret_cast<PFN_##name>(vk.vkGetDeviceProcAddr(device, #name));
        IRIS_VV_DEVICE(IRIS_VV_LOAD_DEVICE)
#undef IRIS_VV_LOAD_DEVICE
        queue = static_cast<VkQueue>(lent.encode_queue);
        VkCommandPoolCreateInfo pool_info {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pool_info.queueFamilyIndex = family;
        vk_check(vk.vkCreateCommandPool(device, &pool_info, nullptr, pool.out(*this)), "vkCreateCommandPool");

        // The session: one reference slot (VUID-VkVideoSessionCreateInfoKHR-maxDpbSlots-04850: with one, one active).
        static const VkExtensionProperties header {VK_STD_VULKAN_VIDEO_CODEC_AV1_ENCODE_EXTENSION_NAME, VK_STD_VULKAN_VIDEO_CODEC_AV1_ENCODE_SPEC_VERSION};
        VkVideoSessionCreateInfoKHR session_info {VK_STRUCTURE_TYPE_VIDEO_SESSION_CREATE_INFO_KHR};
        session_info.queueFamilyIndex = family;
        session_info.pVideoProfile = &profile;
        session_info.pictureFormat = nv12_for(VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        session_info.maxCodedExtent = {length, length};
        session_info.referencePictureFormat = nv12_for(VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR);
        session_info.maxDpbSlots = 1;
        session_info.maxActiveReferencePictures = 1;
        session_info.pStdHeaderVersion = &header;
        vk_check(vk.vkCreateVideoSessionKHR(device, &session_info, nullptr, session.out(*this)), "vkCreateVideoSessionKHR");
        std::uint32_t needs_count = 0;
        vk.vkGetVideoSessionMemoryRequirementsKHR(device, session.get(), &needs_count, nullptr);
        std::vector<VkVideoSessionMemoryRequirementsKHR> needs(needs_count, {VK_STRUCTURE_TYPE_VIDEO_SESSION_MEMORY_REQUIREMENTS_KHR});
        vk.vkGetVideoSessionMemoryRequirementsKHR(device, session.get(), &needs_count, needs.data());
        std::vector<VkBindVideoSessionMemoryInfoKHR> binds;
        for (const auto& need : needs) {
            session_memory.push_back(allocate(need.memoryRequirements, 0));
            VkBindVideoSessionMemoryInfoKHR bind {VK_STRUCTURE_TYPE_BIND_VIDEO_SESSION_MEMORY_INFO_KHR};
            bind.memoryBindIndex = need.memoryBindIndex;
            bind.memory = session_memory.back().get();
            bind.memorySize = need.memoryRequirements.size;
            binds.push_back(bind);
        }
        vk_check(vk.vkBindVideoSessionMemoryKHR(device, session.get(), std::uint32_t(binds.size()), binds.data()), "vkBindVideoSessionMemoryKHR");
        // D22's sequence header: Main, 8-bit 4:2:0, BT.601 matrix at full range.
        StdVideoAV1ColorConfig color {};
        color.flags.color_range = 1;
        color.flags.color_description_present_flag = 1;
        color.BitDepth = BIT_DEPTH;
        color.subsampling_x = color.subsampling_y = 1;
        color.color_primaries = STD_VIDEO_AV1_COLOR_PRIMARIES_UNSPECIFIED;
        color.transfer_characteristics = STD_VIDEO_AV1_TRANSFER_CHARACTERISTICS_UNSPECIFIED;
        color.matrix_coefficients = STD_VIDEO_AV1_MATRIX_COEFFICIENTS_BT_601;
        StdVideoAV1SequenceHeader sequence {};
        sequence.flags.enable_filter_intra = 1;
        sequence.flags.enable_intra_edge_filter = 1;
        sequence.flags.enable_cdef = 1;
        sequence.flags.enable_order_hint = 1;
        sequence.seq_profile = STD_VIDEO_AV1_PROFILE_MAIN;
        int bits = 1;
        while ((1u << bits) < length) ++bits;
        sequence.frame_width_bits_minus_1 = sequence.frame_height_bits_minus_1 = std::uint8_t(bits - 1);
        sequence.max_frame_width_minus_1 = sequence.max_frame_height_minus_1 = std::uint16_t(length - 1);
        sequence.order_hint_bits_minus_1 = ORDER_HINT_BITS - 1;
        sequence.pColorConfig = &color;
        VkVideoEncodeAV1SessionParametersCreateInfoKHR av1_parameters {VK_STRUCTURE_TYPE_VIDEO_ENCODE_AV1_SESSION_PARAMETERS_CREATE_INFO_KHR};
        av1_parameters.pStdSequenceHeader = &sequence;
        VkVideoSessionParametersCreateInfoKHR parameters_info {VK_STRUCTURE_TYPE_VIDEO_SESSION_PARAMETERS_CREATE_INFO_KHR};
        parameters_info.pNext = &av1_parameters;
        parameters_info.videoSession = session.get();
        vk_check(vk.vkCreateVideoSessionParametersKHR(device, &parameters_info, nullptr, parameters.out(*this)), "vkCreateVideoSessionParametersKHR");
        VkVideoEncodeSessionParametersGetInfoKHR get {VK_STRUCTURE_TYPE_VIDEO_ENCODE_SESSION_PARAMETERS_GET_INFO_KHR};
        get.videoSessionParameters = parameters.get();
        std::size_t size = 0;
        vk_check(vk.vkGetEncodedVideoSessionParametersKHR(device, &get, nullptr, &size, nullptr), "vkGetEncodedVideoSessionParametersKHR");
        sequence_header.resize(size);
        vk_check(vk.vkGetEncodedVideoSessionParametersKHR(device, &get, nullptr, &size, sequence_header.data()), "vkGetEncodedVideoSessionParametersKHR");
        const VkDeviceSize align = std::max(caps.minBitstreamBufferOffsetAlignment, caps.minBitstreamBufferSizeAlignment);
        tile_room = (VkDeviceSize{length} * length * 2 + align - 1) / align * align;
    }

    void create_slot (Slot& slot)
    {
        const VkDeviceSize nv12_bytes = VkDeviceSize{length} * length * 3 / 2;
        VkBufferCreateInfo buffer {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        buffer.size = nv12_bytes;
        buffer.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        vk_check(vk.vkCreateBuffer(device, &buffer, nullptr, slot.staging.out(*this)), "vkCreateBuffer (staging)");
        VkMemoryRequirements needs {};
        vk.vkGetBufferMemoryRequirements(device, slot.staging.get(), &needs);
        slot.staging_memory = allocate(needs, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        vk_check(vk.vkBindBufferMemory(device, slot.staging.get(), slot.staging_memory.get(), 0), "vkBindBufferMemory (staging)");
        vk_check(vk.vkMapMemory(device, slot.staging_memory.get(), 0, VK_WHOLE_SIZE, 0, reinterpret_cast<void**>(&slot.staging_map)), "vkMapMemory (staging)");
        buffer.pNext = &profile_list;
        buffer.size = tile_room;
        buffer.usage = VK_BUFFER_USAGE_VIDEO_ENCODE_DST_BIT_KHR;
        vk_check(vk.vkCreateBuffer(device, &buffer, nullptr, slot.bitstream.out(*this)), "vkCreateBuffer (bitstream)");
        vk.vkGetBufferMemoryRequirements(device, slot.bitstream.get(), &needs);
        // The host reads each encoded tile back, so host-cached memory is preferred where the device has it.
        slot.bitstream_memory = allocate(needs, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
        vk_check(vk.vkBindBufferMemory(device, slot.bitstream.get(), slot.bitstream_memory.get(), 0), "vkBindBufferMemory (bitstream)");
        vk_check(vk.vkMapMemory(device, slot.bitstream_memory.get(), 0, VK_WHOLE_SIZE, 0, reinterpret_cast<void**>(&slot.bitstream_map)), "vkMapMemory (bitstream)");
        VkImageCreateInfo image {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        image.pNext = &profile_list;
        image.imageType = VK_IMAGE_TYPE_2D;
        image.format = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
        image.extent = {length, length, 1};
        image.mipLevels = image.arrayLayers = 1;
        image.samples = VK_SAMPLE_COUNT_1_BIT;
        image.tiling = VK_IMAGE_TILING_OPTIMAL;
        image.usage = VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        image.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        vk_check(vk.vkCreateImage(device, &image, nullptr, slot.source.out(*this)), "vkCreateImage (source)");
        vk.vkGetImageMemoryRequirements(device, slot.source.get(), &needs);
        slot.source_memory = allocate(needs, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        vk_check(vk.vkBindImageMemory(device, slot.source.get(), slot.source_memory.get(), 0), "vkBindImageMemory (source)");
        image.usage = VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR;
        vk_check(vk.vkCreateImage(device, &image, nullptr, slot.dpb.out(*this)), "vkCreateImage (dpb)");
        vk.vkGetImageMemoryRequirements(device, slot.dpb.get(), &needs);
        slot.dpb_memory = allocate(needs, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        vk_check(vk.vkBindImageMemory(device, slot.dpb.get(), slot.dpb_memory.get(), 0), "vkBindImageMemory (dpb)");
        VkImageViewCreateInfo view {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
        view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        view.image = slot.source.get();
        vk_check(vk.vkCreateImageView(device, &view, nullptr, slot.source_view.out(*this)), "vkCreateImageView (source)");
        view.image = slot.dpb.get();
        vk_check(vk.vkCreateImageView(device, &view, nullptr, slot.dpb_view.out(*this)), "vkCreateImageView (dpb)");
        VkQueryPoolVideoEncodeFeedbackCreateInfoKHR feedback {VK_STRUCTURE_TYPE_QUERY_POOL_VIDEO_ENCODE_FEEDBACK_CREATE_INFO_KHR};
        feedback.pNext = &profile;
        feedback.encodeFeedbackFlags = VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_BUFFER_OFFSET_BIT_KHR | VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_BYTES_WRITTEN_BIT_KHR;
        VkQueryPoolCreateInfo query {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        query.pNext = &feedback;
        query.queryType = VK_QUERY_TYPE_VIDEO_ENCODE_FEEDBACK_KHR;
        query.queryCount = 1;
        vk_check(vk.vkCreateQueryPool(device, &query, nullptr, slot.query.out(*this)), "vkCreateQueryPool");
        VkCommandBufferAllocateInfo command {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        command.commandPool = pool.get();
        command.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        command.commandBufferCount = 1;
        vk_check(vk.vkAllocateCommandBuffers(device, &command, &slot.command), "vkAllocateCommandBuffers");
        VkFenceCreateInfo fence {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        vk_check(vk.vkCreateFence(device, &fence, nullptr, slot.fence.out(*this)), "vkCreateFence");
    }

    void barrier (VkCommandBuffer command, VkImage image, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags2 src_stage,
                  VkAccessFlags2 src_access, VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access)
    {
        VkImageMemoryBarrier2 b {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        b.srcStageMask = src_stage;
        b.srcAccessMask = src_access;
        b.dstStageMask = dst_stage;
        b.dstAccessMask = dst_access;
        b.oldLayout = from;
        b.newLayout = to;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = image;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkDependencyInfo dependency {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dependency.imageMemoryBarrierCount = 1;
        dependency.pImageMemoryBarriers = &b;
        vk.vkCmdPipelineBarrier2(command, &dependency);
    }

    void run () noexcept
    {
        Iris::FIFO::Queue<Pending>::Consumer consumer(pending_tiles);
        int next = 0, in_flight = 0;
        for (;;) {
            Slot& slot = slots[next];
            if (slot.tile) { finish(slot); --in_flight; }
            const std::uint64_t seen = pending.load();
            std::atomic_thread_fence(std::memory_order_seq_cst);   // IrisQueue.hpp: a consumer about to sleep
            std::optional<Pending> tile = consumer.pop();
            if (tile) {
                slot.tile = std::move(*tile);
                submit(slot);
                if (slot.tile) ++in_flight;   // a failed submit delivered its tile's error and cleared the slot
                next = (next + 1) % IN_FLIGHT;
                continue;
            }
            if (in_flight > 0) {   // nothing new: deliver the oldest in flight
                const bool delivered = finish_oldest(next);
                if (delivered) --in_flight;
                continue;
            }
            if (stopping.load()) break;
            pending.wait(seen);
        }
        for (std::optional<Pending> tile = consumer.pop(); tile; tile = consumer.pop())
            tile->done({}, "the Vulkan AV1 encoder was released before this tile was encoded");
    }

    /// Delivers the slot in flight submitted longest ago: the first holding a tile after `next`, the slot the next tile
    /// takes; false when no slot holds one.
    [[nodiscard]] bool finish_oldest (int next) noexcept
    {
        for (int k = 1; k < IN_FLIGHT; ++k) {
            Slot& oldest = slots[(next + k) % IN_FLIGHT];
            if (!oldest.tile) continue;
            finish(oldest);
            return true;
        }
        return false;
    }

    void submit (Slot& slot) noexcept
    {
        try {
            const VkDeviceSize luma = VkDeviceSize{length} * length;
            std::memcpy(slot.staging_map, slot.tile->nv12.data(), slot.tile->nv12.size());
            VkCommandBuffer command = slot.command;
            vk.vkResetCommandBuffer(command, 0);
            VkCommandBufferBeginInfo begin {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            vk_check(vk.vkBeginCommandBuffer(command, &begin), "vkBeginCommandBuffer");
            barrier(command, slot.source.get(), VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_NONE, 0,
                    VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
            VkBufferImageCopy copies[2] {};
            copies[0].imageSubresource = {VK_IMAGE_ASPECT_PLANE_0_BIT, 0, 0, 1};
            copies[0].imageExtent = {length, length, 1};
            copies[1].bufferOffset = luma;
            copies[1].imageSubresource = {VK_IMAGE_ASPECT_PLANE_1_BIT, 0, 0, 1};
            copies[1].imageExtent = {length / 2, length / 2, 1};
            vk.vkCmdCopyBufferToImage(command, slot.staging.get(), slot.source.get(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 2, copies);
            barrier(command, slot.source.get(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_VIDEO_ENCODE_SRC_KHR, VK_PIPELINE_STAGE_2_COPY_BIT,
                    VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_VIDEO_ENCODE_BIT_KHR, VK_ACCESS_2_VIDEO_ENCODE_READ_BIT_KHR);
            barrier(command, slot.dpb.get(), VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_VIDEO_ENCODE_DPB_KHR, VK_PIPELINE_STAGE_2_NONE, 0,
                    VK_PIPELINE_STAGE_2_VIDEO_ENCODE_BIT_KHR, VK_ACCESS_2_VIDEO_ENCODE_READ_BIT_KHR | VK_ACCESS_2_VIDEO_ENCODE_WRITE_BIT_KHR);
            vk.vkCmdResetQueryPool(command, slot.query.get(), 0, 1);
            VkVideoPictureResourceInfoKHR dpb {VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR};
            dpb.codedExtent = {length, length};
            dpb.imageViewBinding = slot.dpb_view.get();
            VkVideoReferenceSlotInfoKHR bound {VK_STRUCTURE_TYPE_VIDEO_REFERENCE_SLOT_INFO_KHR};
            bound.slotIndex = -1;
            bound.pPictureResource = &dpb;
            VkVideoEncodeRateControlInfoKHR rate {VK_STRUCTURE_TYPE_VIDEO_ENCODE_RATE_CONTROL_INFO_KHR};
            rate.rateControlMode = VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DISABLED_BIT_KHR;
            VkVideoBeginCodingInfoKHR coding {VK_STRUCTURE_TYPE_VIDEO_BEGIN_CODING_INFO_KHR};
            coding.pNext = is_reset ? &rate : nullptr;
            coding.videoSession = session.get();
            coding.videoSessionParameters = parameters.get();
            coding.referenceSlotCount = 1;
            coding.pReferenceSlots = &bound;
            vk.vkCmdBeginVideoCodingKHR(command, &coding);
            if (!is_reset) {   // the session's first use: reset, then a constant q-index
                VkVideoCodingControlInfoKHR control {VK_STRUCTURE_TYPE_VIDEO_CODING_CONTROL_INFO_KHR};
                control.pNext = &rate;
                control.flags = VK_VIDEO_CODING_CONTROL_RESET_BIT_KHR | VK_VIDEO_CODING_CONTROL_ENCODE_RATE_CONTROL_BIT_KHR;
                vk.vkCmdControlVideoCodingKHR(command, &control);
                is_reset = true;
            }
            const std::uint32_t qindex = std::clamp(slot.tile->qindex, av1_caps.minQIndex, av1_caps.maxQIndex);
            StdVideoAV1Quantization quantization {};
            quantization.base_q_idx = std::uint8_t(qindex);
            StdVideoEncodeAV1PictureInfo std_picture {};
            std_picture.flags.error_resilient_mode = 1;
            std_picture.flags.show_frame = 1;
            std_picture.frame_type = STD_VIDEO_AV1_FRAME_TYPE_KEY;
            std_picture.primary_ref_frame = STD_VIDEO_AV1_PRIMARY_REF_NONE;
            std_picture.refresh_frame_flags = ALL_REFERENCE_FRAMES;
            std_picture.render_width_minus_1 = std_picture.render_height_minus_1 = std::uint16_t(length - 1);
            std_picture.TxMode = STD_VIDEO_AV1_TX_MODE_SELECT;
            std_picture.pQuantization = &quantization;
            VkVideoEncodeAV1PictureInfoKHR av1_picture {VK_STRUCTURE_TYPE_VIDEO_ENCODE_AV1_PICTURE_INFO_KHR};
            av1_picture.predictionMode = VK_VIDEO_ENCODE_AV1_PREDICTION_MODE_INTRA_ONLY_KHR;
            av1_picture.rateControlGroup = VK_VIDEO_ENCODE_AV1_RATE_CONTROL_GROUP_INTRA_KHR;
            av1_picture.constantQIndex = qindex;
            av1_picture.pStdPictureInfo = &std_picture;
            for (int& reference : av1_picture.referenceNameSlotIndices) reference = -1;
            StdVideoEncodeAV1ReferenceInfo reference_info {};
            reference_info.frame_type = STD_VIDEO_AV1_FRAME_TYPE_KEY;
            VkVideoEncodeAV1DpbSlotInfoKHR dpb_info {VK_STRUCTURE_TYPE_VIDEO_ENCODE_AV1_DPB_SLOT_INFO_KHR};
            dpb_info.pStdReferenceInfo = &reference_info;
            VkVideoReferenceSlotInfoKHR setup {VK_STRUCTURE_TYPE_VIDEO_REFERENCE_SLOT_INFO_KHR};
            setup.pNext = &dpb_info;
            setup.slotIndex = 0;
            setup.pPictureResource = &dpb;
            VkVideoEncodeInfoKHR encode {VK_STRUCTURE_TYPE_VIDEO_ENCODE_INFO_KHR};
            encode.pNext = &av1_picture;
            encode.dstBuffer = slot.bitstream.get();
            encode.dstBufferRange = tile_room;
            encode.srcPictureResource.sType = VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR;
            encode.srcPictureResource.codedExtent = {length, length};
            encode.srcPictureResource.imageViewBinding = slot.source_view.get();
            encode.pSetupReferenceSlot = &setup;
            vk.vkCmdBeginQuery(command, slot.query.get(), 0, 0);
            vk.vkCmdEncodeVideoKHR(command, &encode);
            vk.vkCmdEndQuery(command, slot.query.get(), 0);
            VkVideoEndCodingInfoKHR end {VK_STRUCTURE_TYPE_VIDEO_END_CODING_INFO_KHR};
            vk.vkCmdEndVideoCodingKHR(command, &end);
            vk_check(vk.vkEndCommandBuffer(command), "vkEndCommandBuffer");
            VkCommandBufferSubmitInfo buffer_info {VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
            buffer_info.commandBuffer = command;
            VkSubmitInfo2 submit_info {VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
            submit_info.commandBufferInfoCount = 1;
            submit_info.pCommandBufferInfos = &buffer_info;
            vk_check(vk.vkQueueSubmit2(queue, 1, &submit_info, slot.fence.get()), "vkQueueSubmit2");
        } catch (const std::exception& error) {
            Pending tile = std::move(*slot.tile);
            slot.tile.reset();
            tile.done({}, error.what());
        }
    }

    void finish (Slot& slot) noexcept
    {
        Pending tile = std::move(*slot.tile);
        slot.tile.reset();
        try {
            // Bounded, so a hung GPU fails the tile by name in place of hanging the encode (VK_TIMEOUT throws).
            constexpr std::uint64_t FENCE_TIMEOUT_NS = 60'000'000'000ull;
            const VkFence fence = slot.fence.get();
            vk_check(vk.vkWaitForFences(device, 1, &fence, VK_TRUE, FENCE_TIMEOUT_NS), "vkWaitForFences (60 s)");
            vk_check(vk.vkResetFences(device, 1, &fence), "vkResetFences");
            std::int32_t result[3] {};
            vk_check(vk.vkGetQueryPoolResults(device, slot.query.get(), 0, 1, sizeof(result), result, sizeof(result), VK_QUERY_RESULT_WITH_STATUS_BIT_KHR),
                     "vkGetQueryPoolResults");
            const auto offset = std::uint32_t(result[0]), bytes = std::uint32_t(result[1]);
            if (result[2] != VK_QUERY_RESULT_STATUS_COMPLETE_KHR || bytes == 0)
                throw std::runtime_error("the tile's encode ended with query status " + std::to_string(result[2]));
            const std::uint8_t* frame = slot.bitstream_map + offset;
            std::vector<std::uint8_t> stream;
            stream.reserve(TEMPORAL_DELIMITER.size() + sequence_header.size() + bytes);
            // The stream opens with a temporal delimiter and the sequence header, each added where the driver wrote none.
            const bool has_delimiter = bytes >= TEMPORAL_DELIMITER.size() && std::equal(TEMPORAL_DELIMITER.begin(), TEMPORAL_DELIMITER.end(), frame);
            if (!has_delimiter) stream.insert(stream.end(), TEMPORAL_DELIMITER.begin(), TEMPORAL_DELIMITER.end());
            const std::uint8_t first_header = frame[has_delimiter ? TEMPORAL_DELIMITER.size() : 0];
            if (obu_type_of(first_header) != ObuType::SEQUENCE_HEADER) stream.insert(stream.end(), sequence_header.begin(), sequence_header.end());
            stream.insert(stream.end(), frame, frame + bytes);
            tile.done(std::move(stream), {});
        } catch (const std::exception& error) {
            tile.done({}, std::string("Vulkan video: ") + error.what());
        }
    }
};

Av1Encoder::Av1Encoder (std::uint32_t tile_length, std::shared_ptr<GpuDevice_t> device) : _impl(std::make_unique<Impl>(tile_length, std::move(device))) {}
Av1Encoder::~Av1Encoder () = default;

void Av1Encoder::encode (std::span<const std::uint8_t> i420, std::uint32_t qindex, Av1TileDone done)
{
    const std::size_t pixels = std::size_t{_impl->length} * _impl->length, chroma = pixels / 4;
    if (i420.size() != pixels * 3 / 2) throw std::invalid_argument("a tile for Vulkan video takes " + std::to_string(pixels * 3 / 2) + " I420 bytes");
    Pending tile {.nv12 = std::vector<std::uint8_t>(pixels * 3 / 2), .qindex = qindex, .done = std::move(done)};
    std::memcpy(tile.nv12.data(), i420.data(), pixels);
    const std::uint8_t *u = i420.data() + pixels, *v = u + chroma;
    std::uint8_t* uv = tile.nv12.data() + pixels;
    for (std::size_t i = 0; i < chroma; ++i) { uv[2 * i] = u[i]; uv[2 * i + 1] = v[i]; }
    _impl->pending_tiles.push(std::move(tile));
    _impl->pending.fetch_add(1);   // after the push: the encoder's fence-then-pop sees it, or sees this count change
    _impl->pending.notify_one();
}

} // namespace IrisSlide::VulkanVideo
