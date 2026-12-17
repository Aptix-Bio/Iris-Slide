// Copyright (c) 2026 Aptix Bio
//
//  IrisSlideVideoDevice.cpp
//  RTM Build_13, Encode_41
//
//  The open build's Vulkan device (ARCHITECTURE D49). volk loads the Vulkan loader at run time, held by one RAII owner
//  for the process, and hands vk-bootstrap its vkGetInstanceProcAddr, so one loader serves both and no target links it. Instance functions are
//  called through vk-bootstrap's table of each instance, so no device rewrites a pointer another device's thread reads.
//  vk-bootstrap has no video queue type (its QueueType is present, graphics, compute or transfer), so the device's queue
//  family is chosen here from each family's video properties and created through vk-bootstrap's custom queue setup.
//
#include "video-ext/IrisSlideVideoDevice.hpp"
#include <volk.h>          // first: it defines VK_NO_PROTOTYPES before any Vulkan header
#include <VkBootstrap.h>
#include <array>
#include <concepts>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace IrisSlide::VideoExt {
namespace {
constexpr std::array AV1_ENCODE_EXTENSIONS {
    VK_KHR_VIDEO_QUEUE_EXTENSION_NAME, VK_KHR_VIDEO_ENCODE_QUEUE_EXTENSION_NAME, VK_KHR_VIDEO_ENCODE_AV1_EXTENSION_NAME};
// Vulkan 1.3, since VK_KHR_video_queue needs synchronization2, which 1.3 makes core.
constexpr std::uint32_t VULKAN_MAJOR = 1;
constexpr std::uint32_t VULKAN_MINOR = 3;
constexpr float ENCODE_QUEUE_PRIORITY = 1.0F;   // the device's one queue

[[noreturn]] void refuse (const std::string& missing)
{
    throw VideoUnavailable("Vulkan video does not start: " + missing);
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

// A vk-bootstrap object destroyed with its owner by vk-bootstrap's own destroy function.
template <std::copy_constructible Object, void (*DESTROY)(const Object&)>
struct Owned {
    Object _vkb;
    explicit Owned (const Object& object) : _vkb(object) {}
    ~Owned () { DESTROY(_vkb); }
    Owned (const Owned&) = delete;
    Owned& operator= (const Owned&) = delete;
};
using OwnedInstance = Owned<vkb::Instance, vkb::destroy_instance>;
using OwnedDevice = Owned<vkb::Device, vkb::destroy_device>;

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

vkb::Instance make_instance ()
{
    const VkResult loaded = process_loader().status();
    if (loaded != VK_SUCCESS)
        refuse("no Vulkan loader (volkInitialize: VkResult " + std::to_string(loaded) + ")");
    const auto instance = vkb::InstanceBuilder(vkGetInstanceProcAddr)
        .set_app_name("Iris-Slide")
        .set_headless()
        .require_api_version(VULKAN_MAJOR, VULKAN_MINOR)
        .build();
    if (!instance && instance.vk_result() == VK_ERROR_INCOMPATIBLE_DRIVER)
        refuse("no Vulkan driver (" + instance.error().message() + ")");
    if (!instance)
        refuse("no Vulkan " + std::to_string(VULKAN_MAJOR) + "." + std::to_string(VULKAN_MINOR) + " instance ("
               + instance.error().message() + ")");
    return instance.value();
}

vkb::Device make_device (const vkb::Instance& instance)
{
    const VkPhysicalDeviceVideoEncodeAV1FeaturesKHR av1 {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VIDEO_ENCODE_AV1_FEATURES_KHR, .videoEncodeAV1 = VK_TRUE};
    const auto devices = vkb::PhysicalDeviceSelector(instance)
        .set_minimum_version(VULKAN_MAJOR, VULKAN_MINOR)
        .add_required_extensions(AV1_ENCODE_EXTENSIONS.size(), AV1_ENCODE_EXTENSIONS.data())
        .add_required_extension_features(av1)
        .select_devices();
    if (!devices && devices.matches_error(vkb::PhysicalDeviceError::no_physical_devices_found))
        refuse("no Vulkan device");
    if (!devices)
        refuse("no Vulkan device offers VK_KHR_video_encode_av1 and its videoEncodeAV1 feature ("
               + joined(devices.detailed_failure_reasons()) + ")");
    const vkb::InstanceDispatchTable table = instance.make_table();
    for (const vkb::PhysicalDevice& candidate : devices.value()) {
        const std::optional<std::uint32_t> family = av1_encode_family(table, candidate.physical_device);
        if (!family)
            continue;
        const auto device = vkb::DeviceBuilder(candidate)
            .custom_queue_setup(std::vector {vkb::CustomQueueDescription(*family, std::vector {ENCODE_QUEUE_PRIORITY})})
            .build();
        if (!device)
            refuse("the device " + candidate.name + " was not made (" + device.error().message() + ")");
        return device.value();
    }
    refuse("no Vulkan device has a queue family that encodes AV1 video");
}
} // namespace

struct Device::Impl {
    OwnedInstance _instance;   // declared first, so it is destroyed after the device made from it
    OwnedDevice _device;
    Impl () : _instance(make_instance()), _device(make_device(_instance._vkb)) {}
};

Device::Device () : _impl(std::make_unique<Impl>()) {}
Device::~Device () = default;
} // namespace IrisSlide::VideoExt
