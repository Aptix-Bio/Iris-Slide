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
#include <cstring>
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
    const VkPhysicalDeviceVulkan13Features features_13 {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
                                                        .synchronization2 = VK_TRUE};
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

void refuse (DeviceUse use, const std::string& missing)
{
    const char* prefix = use == DeviceUse::AV1_ENCODE ? "Vulkan video does not start: " : "Vulkan compute does not start: ";
    throw VideoUnavailable(prefix + missing);
}

void barrier (const vkb::DispatchTable& table, VkCommandBuffer command, VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access,
              VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access)
{
    const VkMemoryBarrier2 memory {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = src_stage, .srcAccessMask = src_access,
                                   .dstStageMask = dst_stage, .dstAccessMask = dst_access};
    const VkDependencyInfo dependency {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &memory};
    table.cmdPipelineBarrier2(command, &dependency);
}

ComputePipeline make_compute_pipeline (const vkb::DispatchTable& table, std::span<const std::uint32_t> spirv, const char* entry,
                                       std::uint32_t first_binding, std::uint32_t buffers, std::uint32_t push_bytes)
{
    std::vector<VkDescriptorSetLayoutBinding> bindings(buffers);
    for (std::uint32_t at = 0; at < buffers; ++at)
        bindings[at] = {.binding = first_binding + at, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1,
                        .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT};
    const VkDescriptorSetLayoutCreateInfo set {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = buffers,
                                               .pBindings = bindings.data()};
    ComputePipeline made {.set_layout = OwnedDescriptorSetLayout::made(table, &vkb::DispatchTable::createDescriptorSetLayout, set,
                                                                      "vkCreateDescriptorSetLayout")};
    const VkDescriptorSetLayout set_layout = made.set_layout.get();
    const VkPushConstantRange push {.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .offset = 0, .size = push_bytes};
    const VkPipelineLayoutCreateInfo layout {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &set_layout,
                                             .pushConstantRangeCount = push_bytes == 0 ? 0U : 1U, .pPushConstantRanges = &push};
    made.layout = OwnedPipelineLayout::made(table, &vkb::DispatchTable::createPipelineLayout, layout, "vkCreatePipelineLayout");
    const VkShaderModuleCreateInfo module {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = spirv.size_bytes(), .pCode = spirv.data()};
    // the pipeline keeps what it needs of the module
    const OwnedShaderModule shader = OwnedShaderModule::made(table, &vkb::DispatchTable::createShaderModule, module, "vkCreateShaderModule");
    const VkComputePipelineCreateInfo pipeline {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                                .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                          .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = shader.get(), .pName = entry},
                                                .layout = made.layout.get()};
    VkPipeline compute = VK_NULL_HANDLE;
    check(table.createComputePipelines(VK_NULL_HANDLE, 1, &pipeline, nullptr, &compute), "vkCreateComputePipelines");
    made.pipeline = OwnedPipeline(table, compute);
    return made;
}

void begin_one_time (const vkb::DispatchTable& table, VkCommandBuffer command)
{
    const VkCommandBufferBeginInfo begin {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    check(table.resetCommandBuffer(command, 0), "vkResetCommandBuffer");
    check(table.beginCommandBuffer(command, &begin), "vkBeginCommandBuffer");
}

Allocator::Allocator (const vkb::Instance& instance, const vkb::Device& device)
{
    const VmaVulkanFunctions functions {.vkGetInstanceProcAddr = instance.fp_vkGetInstanceProcAddr,
                                        .vkGetDeviceProcAddr = device.fp_vkGetDeviceProcAddr};
    const VmaAllocatorCreateInfo info {.physicalDevice = device.physical_device.physical_device, .device = device.device,
                                       .pVulkanFunctions = &functions, .instance = instance.instance,
                                       .vulkanApiVersion = VK_MAKE_API_VERSION(0, VULKAN_MAJOR, VULKAN_MINOR, 0)};
    check(vmaCreateAllocator(&info, &_vma), "vmaCreateAllocator");
}

Allocator::~Allocator ()
{
    vmaDestroyAllocator(_vma);
}

Buffer::Buffer (VmaAllocator allocator, VkDeviceSize bytes, VkBufferUsageFlags usage, Memory memory, const void* next)
    : VmaOwned(allocator), _bytes(bytes)
{
    const VkBufferCreateInfo buffer {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = next, .size = bytes, .usage = usage};
    // Assigned whole in the memory's case, since the exhaustive switch over Memory chooses it at run time.
    VmaAllocationCreateInfo allocation {};
    switch (memory) {
        case Memory::DEVICE_LOCAL:
            allocation = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
            break;
        case Memory::HOST_WRITTEN:
            allocation = {.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT,
                          .usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST};
            break;
        case Memory::HOST_RANDOM:
            allocation = {.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT,
                          .usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST};
            break;
    }
    VmaAllocationInfo info {};
    check(vmaCreateBuffer(_allocator, &buffer, &allocation, &_handle, &_allocation, &info), "vmaCreateBuffer");
    _mapped = static_cast<std::uint8_t*>(info.pMappedData);
}

void Buffer::flush (VkDeviceSize offset, VkDeviceSize bytes) const
{
    check(vmaFlushAllocation(_allocator, _allocation, offset, bytes), "vmaFlushAllocation");
}

void Buffer::invalidate (VkDeviceSize offset, VkDeviceSize bytes) const
{
    check(vmaInvalidateAllocation(_allocator, _allocation, offset, bytes), "vmaInvalidateAllocation");
}

Image::Image (VmaAllocator allocator, const VkImageCreateInfo& info) : VmaOwned(allocator)
{
    const VmaAllocationCreateInfo allocation {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    check(vmaCreateImage(_allocator, &info, &allocation, &_handle, &_allocation, nullptr), "vmaCreateImage");
}

Allocation::Allocation (VmaAllocator allocator, const VkMemoryRequirements& needs) : VmaOwned(allocator)
{
    // Raw memory names its type by flags: VMA takes its AUTO usages only for a buffer or an image it creates, and refuses
    // them here with VK_ERROR_FEATURE_NOT_PRESENT (vk_mem_alloc.h 3.4.0, VmaMemoryUsage; found on the RTX 5070,
    // 2026-12-17). The requirements' memory types bound the choice, and the GPU's own memory is preferred among them.
    const VmaAllocationCreateInfo allocation {.usage = VMA_MEMORY_USAGE_UNKNOWN, .preferredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT};
    VmaAllocationInfo info {};
    check(vmaAllocateMemory(_allocator, &needs, &allocation, &_allocation, &info), "vmaAllocateMemory");
    _handle = info.deviceMemory;
    _offset = info.offset;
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

Submission::Submission (const Device::Impl& device, std::uint32_t sets, std::uint32_t buffers) : _vk(device)
{
    const vkb::DispatchTable& vk = _vk._table;
    const VkCommandPoolCreateInfo pool {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = _vk._compute.family};
    _pool = OwnedCommandPool::made(vk, &vkb::DispatchTable::createCommandPool, pool, "vkCreateCommandPool");
    const VkCommandBufferAllocateInfo command {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = _pool.get(),
                                               .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    check(vk.allocateCommandBuffers(&command, &_command), "vkAllocateCommandBuffers");
    _done = OwnedFence::made(vk, &vkb::DispatchTable::createFence, VkFenceCreateInfo {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}, "vkCreateFence");
    const VkDescriptorPoolSize size {.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = sets * buffers};
    const VkDescriptorPoolCreateInfo descriptors {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = sets,
                                                  .poolSizeCount = 1, .pPoolSizes = &size};
    _sets = OwnedDescriptorPool::made(vk, &vkb::DispatchTable::createDescriptorPool, descriptors, "vkCreateDescriptorPool");
}

void Submission::begin ()
{
    begin_one_time(_vk._table, _command);
}

VkDescriptorSet Submission::set (VkDescriptorSetLayout layout) const
{
    const VkDescriptorSetAllocateInfo allocate {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = _sets.get(),
                                                .descriptorSetCount = 1, .pSetLayouts = &layout};
    VkDescriptorSet set = VK_NULL_HANDLE;
    check(_vk._table.allocateDescriptorSets(&allocate, &set), "vkAllocateDescriptorSets");
    return set;
}

const Buffer& Submission::staged (std::span<const std::byte> bytes)
{
    const Buffer& staged = _staged.emplace_back(_vk._allocator.get(), bytes.size(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT, Memory::HOST_WRITTEN);
    std::memcpy(staged.mapped(), bytes.data(), bytes.size());
    staged.flush(0, bytes.size());
    return staged;
}

void Submission::submit ()
{
    const vkb::DispatchTable& vk = _vk._table;
    // The host's reads after the fence, and the queue's later submissions (a tile's NV12 pass reading what a batch of
    // frames wrote into the arena's device copy), see every write recorded.
    barrier(vk, _command, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT,
            VK_PIPELINE_STAGE_2_HOST_BIT | VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_HOST_READ_BIT | VK_ACCESS_2_MEMORY_READ_BIT);
    check(vk.endCommandBuffer(_command), "vkEndCommandBuffer");
    const VkCommandBufferSubmitInfo command {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = _command};
    const VkSubmitInfo2 info {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .commandBufferInfoCount = 1, .pCommandBufferInfos = &command};
    check(vk.queueSubmit2(_vk._compute.queue, 1, &info, _done.get()), "vkQueueSubmit2");
}

VkResult Submission::wait (std::uint64_t nanoseconds) const noexcept
{
    const VkFence fence = _done.get();
    return _vk._table.waitForFences(1, &fence, VK_TRUE, nanoseconds);
}

void Submission::settle ()
{
    const VkFence fence = _done.get();
    check(_vk._table.resetFences(1, &fence), "vkResetFences");
    check(_vk._table.resetDescriptorPool(_sets.get(), 0), "vkResetDescriptorPool");
    _staged.clear();
}

Device::Device (DeviceUse use) : _impl(std::make_unique<Impl>(use)) {}
Device::~Device () = default;
} // namespace IrisSlide::VideoExt
