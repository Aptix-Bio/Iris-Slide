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
#include <string>
#include <utility>

namespace IrisSlide::VideoExt {
/// Throws std::runtime_error naming @p what and @p result where @p result is not VK_SUCCESS. While the tier starts, the
/// AV1 tile encoder turns it into VideoUnavailable, so the encoder passes to libaom; once a tile is in flight, it is that
/// tile's error.
void check (VkResult result, const char* what);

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

/// A buffer and its VMA allocation, mapped for its life where its memory is the host's; move-only.
class Buffer {
public:
    Buffer () noexcept = default;
    /// A buffer of @p bytes for @p usage in @p memory; @p next is chained into its VkBufferCreateInfo (a video profile
    /// list, which a video buffer needs). Throws naming the failure.
    Buffer (VmaAllocator allocator, VkDeviceSize bytes, VkBufferUsageFlags usage, Memory memory, const void* next = nullptr);
    ~Buffer ();
    Buffer (Buffer&& other) noexcept;
    Buffer& operator= (Buffer&& other) noexcept;
    Buffer (const Buffer&) = delete;
    Buffer& operator= (const Buffer&) = delete;
    VkBuffer get () const noexcept { return _buffer; }
    VkDeviceSize bytes () const noexcept { return _bytes; }
    /// The mapping of a host buffer; null for the GPU's own memory.
    std::uint8_t* mapped () const noexcept { return _mapped; }
    /// The CPU's writes to [@p offset, @p offset + @p bytes) made visible to the GPU; nothing where the memory is coherent.
    void flush (VkDeviceSize offset, VkDeviceSize bytes) const;
    /// The GPU's writes to [@p offset, @p offset + @p bytes) made visible to the CPU; nothing where the memory is coherent.
    void invalidate (VkDeviceSize offset, VkDeviceSize bytes) const;
private:
    void reset () noexcept;
    VmaAllocator  _allocator = VK_NULL_HANDLE;
    VkBuffer      _buffer = VK_NULL_HANDLE;
    VmaAllocation _allocation = VK_NULL_HANDLE;
    VkDeviceSize  _bytes = 0;
    std::uint8_t* _mapped = nullptr;
};

/// An image and its VMA allocation in the GPU's own memory; move-only.
class Image {
public:
    Image () noexcept = default;
    /// An image as @p info describes, in the GPU's own memory. Throws naming the failure.
    Image (VmaAllocator allocator, const VkImageCreateInfo& info);
    ~Image ();
    Image (Image&& other) noexcept;
    Image& operator= (Image&& other) noexcept;
    Image (const Image&) = delete;
    Image& operator= (const Image&) = delete;
    VkImage get () const noexcept { return _image; }
private:
    void reset () noexcept;
    VmaAllocator  _allocator = VK_NULL_HANDLE;
    VkImage       _image = VK_NULL_HANDLE;
    VmaAllocation _allocation = VK_NULL_HANDLE;
};

/// Memory VMA allocated for @p needs (a video session's), freed with its owner; move-only.
class Allocation {
public:
    Allocation () noexcept = default;
    Allocation (VmaAllocator allocator, const VkMemoryRequirements& needs);
    ~Allocation ();
    Allocation (Allocation&& other) noexcept;
    Allocation& operator= (Allocation&& other) noexcept;
    Allocation (const Allocation&) = delete;
    Allocation& operator= (const Allocation&) = delete;
    VkDeviceMemory memory () const noexcept { return _info.deviceMemory; }
    VkDeviceSize offset () const noexcept { return _info.offset; }
private:
    void reset () noexcept;
    VmaAllocator      _allocator = VK_NULL_HANDLE;
    VmaAllocation     _allocation = VK_NULL_HANDLE;
    VmaAllocationInfo _info {};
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
} // namespace IrisSlide::VideoExt
#endif /* IrisSlideVideoDevicePriv_hpp */
