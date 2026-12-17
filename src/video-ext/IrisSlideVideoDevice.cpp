// Copyright (c) 2026 Aptix Bio
//
//  IrisSlideVideoDevice.cpp
//  RTM Build_13, Encode_41
//
//  The open build's Vulkan device (ARCHITECTURE D49). volk loads the Vulkan loader at run time, held by one RAII owner
//  for the process, and hands vk-bootstrap its vkGetInstanceProcAddr, so one loader serves both and no target links it.
//  Every Vulkan call goes through vk-bootstrap's dispatch table of the instance or the device, so no device rewrites a
//  pointer another device's thread reads. vk-bootstrap has no video queue type (its QueueType is present, graphics,
//  compute or transfer), so the device's queue families are chosen here, the AV1 encode family from each family's video
//  properties, and created through vk-bootstrap's custom queue setup. VMA allocates the device's memory; its
//  implementation is compiled here alone.
//
#define VMA_IMPLEMENTATION
#include "video-ext/IrisSlideVideoDevicePriv.hpp"
#include <array>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace IrisSlide::VideoExt {
namespace {
constexpr std::array AV1_ENCODE_EXTENSIONS {
    VK_KHR_VIDEO_QUEUE_EXTENSION_NAME, VK_KHR_VIDEO_ENCODE_QUEUE_EXTENSION_NAME, VK_KHR_VIDEO_ENCODE_AV1_EXTENSION_NAME};
// Vulkan 1.3, since VK_KHR_video_queue needs synchronization2, which 1.3 makes core and every submission here uses.
constexpr std::uint32_t VULKAN_MAJOR = 1;
constexpr std::uint32_t VULKAN_MINOR = 3;
constexpr float QUEUE_PRIORITY = 1.0F;   // each family's one queue

[[noreturn]] void refuse (DeviceUse use, const std::string& missing)
{
    const char* prefix = use == DeviceUse::AV1_ENCODE ? "Vulkan video does not start: " : "Vulkan compute does not start: ";
    throw VideoUnavailable(prefix + missing);
}

std::string joined (const std::vector<std::string>& reasons)
{
    std::string text;
    for (const std::string& reason : reasons)
        text += (text.empty() ? "" : "; ") + reason;
    return text;
}

// The first queue family of @p device that encodes AV1 video, or none; @p instance is the table of the device's instance.
std::optional<std::uint32_t> av1_encode_family (const vkb::InstanceDispatchTable& instance, VkPhysicalDevice device)
{
    std::uint32_t count = 0;
    instance.getPhysicalDeviceQueueFamilyProperties2(device, &count, nullptr);
    std::vector<VkQueueFamilyVideoPropertiesKHR> video(count, {.sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_VIDEO_PROPERTIES_KHR});
    std::vector<VkQueueFamilyProperties2> families(count, {.sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2});
    for (std::uint32_t family = 0; family < count; ++family)
        families[family].pNext = &video[family];
    instance.getPhysicalDeviceQueueFamilyProperties2(device, &count, families.data());
    for (std::uint32_t family = 0; family < count; ++family) {
        const bool encodes = (families[family].queueFamilyProperties.queueFlags & VK_QUEUE_VIDEO_ENCODE_BIT_KHR) != 0;
        const bool av1 = (video[family].videoCodecOperations & VK_VIDEO_CODEC_OPERATION_ENCODE_AV1_BIT_KHR) != 0;
        if (encodes && av1)
            return family;
    }
    return std::nullopt;
}

// The first queue family of @p device that runs compute, or none.
std::optional<std::uint32_t> compute_family (const vkb::PhysicalDevice& device)
{
    const std::vector<VkQueueFamilyProperties> families = device.get_queue_families();
    for (std::uint32_t family = 0; family < families.size(); ++family)
        if ((families[family].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0)
            return family;
    return std::nullopt;
}

// The device's queue families: its compute family and, for AV1 encode, its encode family; one queue where they are one.
struct Families {
    std::uint32_t                compute = 0;
    std::optional<std::uint32_t> encode;
};

std::optional<Families> families_of (const vkb::InstanceDispatchTable& table, const vkb::PhysicalDevice& device, DeviceUse use)
{
    const std::optional<std::uint32_t> compute = compute_family(device);
    if (!compute)
        return std::nullopt;
    if (use == DeviceUse::COMPUTE)
        return Families {.compute = *compute};
    const std::optional<std::uint32_t> encode = av1_encode_family(table, device.physical_device);
    if (!encode)
        return std::nullopt;
    return Families {.compute = *compute, .encode = encode};
}

// volk's Vulkan loader: loaded by volkInitialize in the constructor and freed by volkFinalize in the destructor. One lives
// for the process, in process_loader(), since vk-bootstrap keeps the first vkGetInstanceProcAddr it is handed for the
// process (its VulkanFunctions::init_vulkan_funcs), so a loader freed and loaded again would leave vk-bootstrap calling
// into the freed library. It is made at the first device, after which vk-bootstrap's own static is made, so at exit
// vk-bootstrap's is destroyed first and this one frees the loader last. A failed load stays failed for the process.
class Loader {
public:
    Loader () : _status(volkInitialize()) {}
    ~Loader ()
    {
        if (_status == VK_SUCCESS)
            volkFinalize();
    }
    Loader (const Loader&) = delete;
    Loader& operator= (const Loader&) = delete;
    VkResult status () const noexcept { return _status; }
private:
    VkResult _status;
};

// The process's loader; a function-local static, so the first device's thread makes it and any other waits that once.
const Loader& process_loader ()
{
    static const Loader loader;
    return loader;
}

vkb::Instance make_instance (DeviceUse use)
{
    const VkResult loaded = process_loader().status();
    if (loaded != VK_SUCCESS)
        refuse(use, "no Vulkan loader (volkInitialize: VkResult " + std::to_string(loaded) + ")");
    const auto instance = vkb::InstanceBuilder(vkGetInstanceProcAddr)
        .set_app_name("Iris-Slide")
        .set_headless()
        .require_api_version(VULKAN_MAJOR, VULKAN_MINOR)
        .build();
    if (!instance && instance.vk_result() == VK_ERROR_INCOMPATIBLE_DRIVER)
        refuse(use, "no Vulkan driver (" + instance.error().message() + ")");
    if (!instance)
        refuse(use, "no Vulkan " + std::to_string(VULKAN_MAJOR) + "." + std::to_string(VULKAN_MINOR) + " instance ("
                    + instance.error().message() + ")");
    return instance.value();
}

std::vector<vkb::PhysicalDevice> candidates (const vkb::Instance& instance, DeviceUse use)
{
    VkPhysicalDeviceVulkan13Features features_13 {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    features_13.synchronization2 = VK_TRUE;
    vkb::PhysicalDeviceSelector selector(instance);
    selector.set_minimum_version(VULKAN_MAJOR, VULKAN_MINOR).set_required_features_13(features_13);
    if (use == DeviceUse::AV1_ENCODE) {
        const VkPhysicalDeviceVideoEncodeAV1FeaturesKHR av1 {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VIDEO_ENCODE_AV1_FEATURES_KHR, .videoEncodeAV1 = VK_TRUE};
        selector.add_required_extensions(AV1_ENCODE_EXTENSIONS.size(), AV1_ENCODE_EXTENSIONS.data())
            .add_required_extension_features(av1);
    }
    const auto devices = selector.select_devices();
    if (!devices && devices.matches_error(vkb::PhysicalDeviceError::no_physical_devices_found))
        refuse(use, "no Vulkan device");
    if (!devices && use == DeviceUse::AV1_ENCODE)
        refuse(use, "no Vulkan device offers VK_KHR_video_encode_av1 and its videoEncodeAV1 feature ("
                    + joined(devices.detailed_failure_reasons()) + ")");
    if (!devices)
        refuse(use, "no Vulkan " + std::to_string(VULKAN_MAJOR) + "." + std::to_string(VULKAN_MINOR)
                    + " device with synchronization2 (" + joined(devices.detailed_failure_reasons()) + ")");
    return devices.value();
}

vkb::Device make_device (const vkb::Instance& instance, const vkb::InstanceDispatchTable& table, DeviceUse use)
{
    for (const vkb::PhysicalDevice& candidate : candidates(instance, use)) {
        const std::optional<Families> families = families_of(table, candidate, use);
        if (!families)
            continue;
        std::vector queues {vkb::CustomQueueDescription(families->compute, std::vector {QUEUE_PRIORITY})};
        if (families->encode && *families->encode != families->compute)
            queues.emplace_back(*families->encode, std::vector {QUEUE_PRIORITY});
        const auto device = vkb::DeviceBuilder(candidate).custom_queue_setup(queues).build();
        if (!device)
            refuse(use, "the device " + candidate.name + " was not made (" + device.error().message() + ")");
        return device.value();
    }
    if (use == DeviceUse::AV1_ENCODE)
        refuse(use, "no Vulkan device has a queue family that encodes AV1 video and one that runs compute");
    refuse(use, "no Vulkan device has a queue family that runs compute");
}

Queue queue_of (const vkb::DispatchTable& table, std::uint32_t family)
{
    Queue queue {.family = family};
    table.getDeviceQueue(family, 0, &queue.queue);
    return queue;
}
} // namespace

void check (VkResult result, const char* what)
{
    if (result != VK_SUCCESS)
        throw std::runtime_error(std::string("Vulkan: ") + what + " failed with VkResult " + std::to_string(int(result)));
}

Allocator::Allocator (const vkb::Instance& instance, const vkb::Device& device)
{
    VmaVulkanFunctions functions {};
    functions.vkGetInstanceProcAddr = instance.fp_vkGetInstanceProcAddr;
    functions.vkGetDeviceProcAddr = device.fp_vkGetDeviceProcAddr;
    VmaAllocatorCreateInfo info {};
    info.physicalDevice = device.physical_device.physical_device;
    info.device = device.device;
    info.pVulkanFunctions = &functions;
    info.instance = instance.instance;
    info.vulkanApiVersion = VK_MAKE_API_VERSION(0, VULKAN_MAJOR, VULKAN_MINOR, 0);
    check(vmaCreateAllocator(&info, &_vma), "vmaCreateAllocator");
}

Allocator::~Allocator ()
{
    vmaDestroyAllocator(_vma);
}

Buffer::Buffer (VmaAllocator allocator, VkDeviceSize bytes, VkBufferUsageFlags usage, Memory memory, const void* next)
    : _allocator(allocator), _bytes(bytes)
{
    VkBufferCreateInfo buffer {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    buffer.pNext = next;
    buffer.size = bytes;
    buffer.usage = usage;
    VmaAllocationCreateInfo allocation {};
    switch (memory) {
        case Memory::DEVICE_LOCAL:
            allocation.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
            break;
        case Memory::HOST_WRITTEN:
            allocation.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
            allocation.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
            break;
        case Memory::HOST_RANDOM:
            allocation.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
            allocation.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
            break;
    }
    VmaAllocationInfo info {};
    check(vmaCreateBuffer(_allocator, &buffer, &allocation, &_buffer, &_allocation, &info), "vmaCreateBuffer");
    _mapped = static_cast<std::uint8_t*>(info.pMappedData);
}

Buffer::~Buffer ()
{
    reset();
}

Buffer::Buffer (Buffer&& other) noexcept
    : _allocator(other._allocator), _buffer(std::exchange(other._buffer, VK_NULL_HANDLE)),
      _allocation(std::exchange(other._allocation, VK_NULL_HANDLE)), _bytes(std::exchange(other._bytes, 0)),
      _mapped(std::exchange(other._mapped, nullptr))
{
}

Buffer& Buffer::operator= (Buffer&& other) noexcept
{
    if (this != &other) {
        reset();
        _allocator = other._allocator;
        _buffer = std::exchange(other._buffer, VK_NULL_HANDLE);
        _allocation = std::exchange(other._allocation, VK_NULL_HANDLE);
        _bytes = std::exchange(other._bytes, 0);
        _mapped = std::exchange(other._mapped, nullptr);
    }
    return *this;
}

void Buffer::flush (VkDeviceSize offset, VkDeviceSize bytes) const
{
    check(vmaFlushAllocation(_allocator, _allocation, offset, bytes), "vmaFlushAllocation");
}

void Buffer::invalidate (VkDeviceSize offset, VkDeviceSize bytes) const
{
    check(vmaInvalidateAllocation(_allocator, _allocation, offset, bytes), "vmaInvalidateAllocation");
}

void Buffer::reset () noexcept
{
    if (_buffer != VK_NULL_HANDLE)
        vmaDestroyBuffer(_allocator, std::exchange(_buffer, VK_NULL_HANDLE), std::exchange(_allocation, VK_NULL_HANDLE));
}

Image::Image (VmaAllocator allocator, const VkImageCreateInfo& info) : _allocator(allocator)
{
    VmaAllocationCreateInfo allocation {};
    allocation.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    check(vmaCreateImage(_allocator, &info, &allocation, &_image, &_allocation, nullptr), "vmaCreateImage");
}

Image::~Image ()
{
    reset();
}

Image::Image (Image&& other) noexcept
    : _allocator(other._allocator), _image(std::exchange(other._image, VK_NULL_HANDLE)),
      _allocation(std::exchange(other._allocation, VK_NULL_HANDLE))
{
}

Image& Image::operator= (Image&& other) noexcept
{
    if (this != &other) {
        reset();
        _allocator = other._allocator;
        _image = std::exchange(other._image, VK_NULL_HANDLE);
        _allocation = std::exchange(other._allocation, VK_NULL_HANDLE);
    }
    return *this;
}

void Image::reset () noexcept
{
    if (_image != VK_NULL_HANDLE)
        vmaDestroyImage(_allocator, std::exchange(_image, VK_NULL_HANDLE), std::exchange(_allocation, VK_NULL_HANDLE));
}

Allocation::Allocation (VmaAllocator allocator, const VkMemoryRequirements& needs) : _allocator(allocator)
{
    // Raw memory names its type by flags: VMA takes its AUTO usages only for a buffer or an image it creates, and refuses
    // them here with VK_ERROR_FEATURE_NOT_PRESENT (vk_mem_alloc.h 3.4.0, VmaMemoryUsage; found on the RTX 5070,
    // 2026-12-17). The requirements' memory types bound the choice, and the GPU's own memory is preferred among them.
    VmaAllocationCreateInfo allocation {};
    allocation.usage = VMA_MEMORY_USAGE_UNKNOWN;
    allocation.preferredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    check(vmaAllocateMemory(_allocator, &needs, &allocation, &_allocation, &_info), "vmaAllocateMemory");
}

Allocation::~Allocation ()
{
    reset();
}

Allocation::Allocation (Allocation&& other) noexcept
    : _allocator(other._allocator), _allocation(std::exchange(other._allocation, VK_NULL_HANDLE)), _info(other._info)
{
}

Allocation& Allocation::operator= (Allocation&& other) noexcept
{
    if (this != &other) {
        reset();
        _allocator = other._allocator;
        _allocation = std::exchange(other._allocation, VK_NULL_HANDLE);
        _info = other._info;
    }
    return *this;
}

void Allocation::reset () noexcept
{
    if (_allocation != VK_NULL_HANDLE)
        vmaFreeMemory(_allocator, std::exchange(_allocation, VK_NULL_HANDLE));
}

Device::Impl::Impl (DeviceUse use)
    : _instance(make_instance(use)), _instance_table(_instance._vkb.make_table()),
      _device(make_device(_instance._vkb, _instance_table, use)), _table(_device._vkb.make_table()),
      _allocator(_instance._vkb, _device._vkb)
{
    // The queues: one of each family custom_queue_setup named, found again from the device's own physical device.
    const std::optional<Families> families = families_of(_instance_table, _device._vkb.physical_device, use);
    if (!families)
        refuse(use, "the device " + _device._vkb.physical_device.name + " lost the queue families it was chosen for");
    _compute = queue_of(_table, families->compute);
    if (families->encode)
        _encode = queue_of(_table, *families->encode);
}

Device::Device (DeviceUse use) : _impl(std::make_unique<Impl>(use)) {}
Device::~Device () = default;
} // namespace IrisSlide::VideoExt
