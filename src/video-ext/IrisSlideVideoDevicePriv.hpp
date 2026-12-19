// Copyright (c) 2026 Aptix Bio
//
//  IrisSlideVideoDevicePriv.hpp
//  RTM Build_13, Encode_40
//
//  The open build's Vulkan device as src/video-ext/'s own files see it (ARCHITECTURE D49): its vk-bootstrap objects and
//  dispatch tables, its queues and its VMA allocator, and the RAII owners every other object of src/video-ext/ is held
//  by. Only src/video-ext/'s files include it, so vk-bootstrap's, volk's and VMA's headers stay there (Build_10).
//
//  Every Vulkan call goes through vk-bootstrap's dispatch table of the instance or the device, so no object rewrites a
//  process-wide function pointer another thread reads; volk only loads the Vulkan loader.
//
#ifndef IrisSlideVideoDevicePriv_hpp
#define IrisSlideVideoDevicePriv_hpp
#include "video-ext/IrisSlideVideoDevice.hpp"
#include <volk.h>          // first: it defines VK_NO_PROTOTYPES before any Vulkan header
#include <VkBootstrap.h>
// VMA finds Vulkan's functions through the two loader entry points the device gives it (VmaVulkanFunctions), since no
// Vulkan prototype is linked.
#define VMA_STATIC_VULKAN_FUNCTIONS 0
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1
#include <vk_mem_alloc.h>

#include <concepts>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace IrisSlide::VideoExt {
/// Throws std::runtime_error naming @p what and @p result where @p result is not VK_SUCCESS. While the tier starts, the
/// AV1 tile encoder turns it into VideoUnavailable, so the encoder passes to libaom; once a tile is in flight, it is that
/// tile's error.
void check (VkResult result, const char* what);
/// Throws VideoUnavailable naming @p missing, prefixed by what does not start for @p use (Vulkan video, or compute).
[[noreturn]] void refuse (DeviceUse use, const std::string& missing);
/// A submission not done in a minute is a hung device: its work fails by name in place of hanging the encode.
constexpr std::uint64_t FENCE_TIMEOUT_NS = 60'000'000'000ULL;
/// Every write of @p src_stage's @p src_access made visible to @p dst_stage's @p dst_access, recorded into @p command.
void barrier (const vkb::DispatchTable& table, VkCommandBuffer command, VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access,
              VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access);

/// A vk-bootstrap object destroyed with its owner by vk-bootstrap's own destroy function.
template <std::copy_constructible Object, void (*DESTROY)(const Object&)>
struct VkbOwned {
    Object _vkb;
    explicit VkbOwned (const Object& object) : _vkb(object) {}
    ~VkbOwned () { DESTROY(_vkb); }
    VkbOwned (const VkbOwned&) = delete;
    VkbOwned& operator= (const VkbOwned&) = delete;
};
using OwnedInstance = VkbOwned<vkb::Instance, vkb::destroy_instance>;
using OwnedDevice = VkbOwned<vkb::Device, vkb::destroy_device>;

/// A Vulkan object of the device, destroyed through the device's dispatch table by @p DESTROY; move-only.
template <class Handle, void (vkb::DispatchTable::*DESTROY)(Handle, const VkAllocationCallbacks*) const noexcept>
class Owned {
public:
    Owned () noexcept = default;
    Owned (const vkb::DispatchTable& table, Handle handle) noexcept : _table(&table), _handle(handle) {}
    ~Owned () { reset(); }
    Owned (Owned&& other) noexcept : _table(other._table), _handle(std::exchange(other._handle, VK_NULL_HANDLE)) {}
    Owned& operator= (Owned&& other) noexcept
    {
        if (this != &other) {
            reset();
            _table = other._table;
            _handle = std::exchange(other._handle, VK_NULL_HANDLE);
        }
        return *this;
    }
    Owned (const Owned&) = delete;
    Owned& operator= (const Owned&) = delete;
    Handle get () const noexcept { return _handle; }
    /// The object @p create makes on @p table's device from @p info, owned. Throws naming @p what where it fails.
    template <class Info>
    static Owned made (const vkb::DispatchTable& table,
                       VkResult (vkb::DispatchTable::*create)(const Info*, const VkAllocationCallbacks*, Handle*) const noexcept,
                       const Info& info, const char* what)
    {
        Handle handle = VK_NULL_HANDLE;
        check((table.*create)(&info, nullptr, &handle), what);
        return {table, handle};
    }
private:
    void reset () noexcept
    {
        if (_handle != VK_NULL_HANDLE) (_table->*DESTROY)(std::exchange(_handle, VK_NULL_HANDLE), nullptr);
    }
    const vkb::DispatchTable* _table = nullptr;
    Handle _handle = VK_NULL_HANDLE;
};
using OwnedFence = Owned<VkFence, &vkb::DispatchTable::destroyFence>;
using OwnedSemaphore = Owned<VkSemaphore, &vkb::DispatchTable::destroySemaphore>;
using OwnedCommandPool = Owned<VkCommandPool, &vkb::DispatchTable::destroyCommandPool>;
using OwnedImageView = Owned<VkImageView, &vkb::DispatchTable::destroyImageView>;
using OwnedQueryPool = Owned<VkQueryPool, &vkb::DispatchTable::destroyQueryPool>;
using OwnedShaderModule = Owned<VkShaderModule, &vkb::DispatchTable::destroyShaderModule>;
using OwnedDescriptorSetLayout = Owned<VkDescriptorSetLayout, &vkb::DispatchTable::destroyDescriptorSetLayout>;
using OwnedDescriptorPool = Owned<VkDescriptorPool, &vkb::DispatchTable::destroyDescriptorPool>;
using OwnedPipelineLayout = Owned<VkPipelineLayout, &vkb::DispatchTable::destroyPipelineLayout>;
using OwnedPipeline = Owned<VkPipeline, &vkb::DispatchTable::destroyPipeline>;
using OwnedVideoSession = Owned<VkVideoSessionKHR, &vkb::DispatchTable::destroyVideoSessionKHR>;
using OwnedVideoSessionParameters = Owned<VkVideoSessionParametersKHR, &vkb::DispatchTable::destroyVideoSessionParametersKHR>;

/// @p command, of a pool made to reset its buffers, reset and begun for one submission. Throws naming the call that failed.
void begin_one_time (const vkb::DispatchTable& table, VkCommandBuffer command);

/// A compute pipeline and the layouts it is made with, destroyed in reverse: the pipeline, its layout, its set's layout.
struct ComputePipeline {
    OwnedDescriptorSetLayout set_layout;
    OwnedPipelineLayout      layout;
    OwnedPipeline            pipeline;
};
/// @p spirv's @p entry as a compute pipeline on @p table's device, binding @p buffers storage buffers from @p first_binding
/// and taking @p push_bytes of push constants (none where 0). Throws naming the call that failed.
ComputePipeline make_compute_pipeline (const vkb::DispatchTable& table, std::span<const std::uint32_t> spirv, const char* entry,
                                       std::uint32_t first_binding, std::uint32_t buffers, std::uint32_t push_bytes);

/// The device's VMA allocator: made with the device and destroyed before it.
class Allocator {
public:
    Allocator (const vkb::Instance& instance, const vkb::Device& device);
    ~Allocator ();
    Allocator (const Allocator&) = delete;
    Allocator& operator= (const Allocator&) = delete;
    VmaAllocator get () const noexcept { return _vma; }
private:
    VmaAllocator _vma = VK_NULL_HANDLE;
};

/// Where a buffer's memory is and who reads it: the GPU's own memory; host memory the CPU writes and the GPU reads once
/// (written in order, so write-combined memory serves); or host memory the CPU reads, or reads and writes, in any order
/// (host-cached where the device has it). Host memory is mapped for the buffer's life.
enum class Memory : std::uint8_t { DEVICE_LOCAL, HOST_WRITTEN, HOST_RANDOM };

/// A VMA allocation and the object made with it, a buffer, an image or the allocation's own memory, freed together by
/// @p FREE; move-only. Buffer, Image and Allocation are its three uses.
template <class Handle, void (*FREE)(VmaAllocator, Handle, VmaAllocation)>
class VmaOwned {
public:
    VmaOwned () noexcept = default;
    ~VmaOwned () { reset(); }
    VmaOwned (VmaOwned&& other) noexcept
        : _allocator(other._allocator), _handle(std::exchange(other._handle, Handle {})),
          _allocation(std::exchange(other._allocation, VK_NULL_HANDLE))
    {
    }
    VmaOwned& operator= (VmaOwned&& other) noexcept
    {
        if (this != &other) {
            reset();
            _allocator = other._allocator;
            _handle = std::exchange(other._handle, Handle {});
            _allocation = std::exchange(other._allocation, VK_NULL_HANDLE);
        }
        return *this;
    }
    VmaOwned (const VmaOwned&) = delete;
    VmaOwned& operator= (const VmaOwned&) = delete;
    Handle get () const noexcept { return _handle; }
protected:
    explicit VmaOwned (VmaAllocator allocator) noexcept : _allocator(allocator) {}
    VmaAllocator  _allocator = VK_NULL_HANDLE;
    Handle        _handle {};
    VmaAllocation _allocation = VK_NULL_HANDLE;
private:
    void reset () noexcept
    {
        if (_allocation != VK_NULL_HANDLE) FREE(_allocator, std::exchange(_handle, Handle {}), std::exchange(_allocation, VK_NULL_HANDLE));
    }
};
/// An allocation's own memory freed; its VkDeviceMemory is VMA's to release.
inline void free_memory (VmaAllocator allocator, VkDeviceMemory, VmaAllocation allocation) { vmaFreeMemory(allocator, allocation); }

/// A buffer and its VMA allocation, mapped for its life where its memory is the host's; move-only.
class Buffer : public VmaOwned<VkBuffer, &vmaDestroyBuffer> {
public:
    Buffer () noexcept = default;
    /// A buffer of @p bytes for @p usage in @p memory; @p next is chained into its VkBufferCreateInfo (a video profile
    /// list, which a video buffer needs). Throws naming the failure.
    Buffer (VmaAllocator allocator, VkDeviceSize bytes, VkBufferUsageFlags usage, Memory memory, const void* next = nullptr);
    VkDeviceSize bytes () const noexcept { return _bytes; }
    /// The mapping of a host buffer; null for the GPU's own memory.
    std::uint8_t* mapped () const noexcept { return _mapped; }
    /// The CPU's writes to [@p offset, @p offset + @p bytes) made visible to the GPU; nothing where the memory is coherent.
    void flush (VkDeviceSize offset, VkDeviceSize bytes) const;
    /// The GPU's writes to [@p offset, @p offset + @p bytes) made visible to the CPU; nothing where the memory is coherent.
    void invalidate (VkDeviceSize offset, VkDeviceSize bytes) const;
private:
    VkDeviceSize  _bytes = 0;
    std::uint8_t* _mapped = nullptr;
};

/// An image and its VMA allocation in the GPU's own memory; move-only.
class Image : public VmaOwned<VkImage, &vmaDestroyImage> {
public:
    Image () noexcept = default;
    /// An image as @p info describes, in the GPU's own memory. Throws naming the failure.
    Image (VmaAllocator allocator, const VkImageCreateInfo& info);
};

/// Memory VMA allocated for @p needs (a video session's), freed with its owner; get() is its VkDeviceMemory; move-only.
class Allocation : public VmaOwned<VkDeviceMemory, &free_memory> {
public:
    Allocation () noexcept = default;
    Allocation (VmaAllocator allocator, const VkMemoryRequirements& needs);
    VkDeviceSize offset () const noexcept { return _offset; }
private:
    VkDeviceSize _offset = 0;
};

/// A queue of the device and the family it is in.
struct Queue {
    std::uint32_t family = 0;
    VkQueue       queue = VK_NULL_HANDLE;
};

struct Device::Impl {
    OwnedInstance              _instance;   // declared first, so it is destroyed after everything made from it
    vkb::InstanceDispatchTable _instance_table;
    OwnedDevice                _device;
    vkb::DispatchTable         _table;
    Queue                      _compute;
    std::optional<Queue>       _encode;     // where the device was made for AV1 encode
    Allocator                  _allocator;  // declared last, so it is destroyed before the device
    explicit Impl (DeviceUse use);
};

/// RTM Decode_16, Decode_17: one submission at a time on the device's compute queue: a command buffer of its own pool, the fence its submission
/// signals, a pool of descriptor sets for what it records, and the host copies of the bytes it uploads, kept until it
/// completes. A batch of the frames' decode and a test's run of a stage are each one.
class Submission {
public:
    /// Its pool holds @p sets sets of @p buffers storage buffers each. Throws naming the call that failed.
    Submission (const Device::Impl& device, std::uint32_t sets, std::uint32_t buffers);
    VkCommandBuffer command () const noexcept { return _command; }
    /// The command buffer reset and begun. Throws naming the call that failed.
    void begin ();
    /// A descriptor set of @p layout from the pool, until settle. Throws naming the call that failed.
    VkDescriptorSet set (VkDescriptorSetLayout layout) const;
    /// @p bytes in host memory the GPU reads, kept until settle, for a copy this submission records.
    const Buffer& staged (std::span<const std::byte> bytes);
    /// Every write recorded made visible to the host's reads and to the queue's later submissions, the command buffer
    /// ended and submitted. Throws naming the
    /// call that failed.
    void submit ();
    /// VK_SUCCESS once the submission completed; VK_TIMEOUT where @p nanoseconds passed first (0 asks without waiting);
    /// the VkResult of a lost device otherwise.
    VkResult wait (std::uint64_t nanoseconds) const noexcept;
    /// After the submission completed, or with none made: the fence, the sets and the staged copies freed for the next.
    void settle ();
protected:
    const Device::Impl& _vk;
private:
    OwnedCommandPool    _pool;
    VkCommandBuffer     _command = VK_NULL_HANDLE;
    OwnedFence          _done;
    OwnedDescriptorPool _sets;
    std::vector<Buffer> _staged;
};
} // namespace IrisSlide::VideoExt
#endif /* IrisSlideVideoDevicePriv_hpp */
