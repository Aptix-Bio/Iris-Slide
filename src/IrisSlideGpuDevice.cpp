//
//  IrisSlideGpuDevice.cpp
//  RTM Encode_37
//  Iris
//
//  The open build's stripped-down GPU device (IrisSlideGpuDevice.hpp), moved 2026-12-13 from Iris-HTJ2K, where
//  it was the rudimentary device, and changed only where named here: Vulkan is loaded through this file's own
//  entry-point tables (as volk loads it, with no volk), and a device made with encodes_av1 has its GPU's AV1 encode
//  queue, lent to the open AV1 tile encoder.
//
//  Built as a Vulkan tutorial builds its first compute program: Vulkan 1.3 loaded at run time, so nothing links a
//  Vulkan library; one compute queue; a timeline semaphore that each submission signals with its ticket, so whether a
//  submission has completed is one read with no wait; one memory allocation a buffer; and a global memory barrier after
//  each copy and dispatch. A submission's command buffer and descriptor pools are reused once its ticket has completed;
//  a write's staging buffer is made for it and destroyed once its submission completes. Nothing waits but flush and the
//  destructor. Every Vulkan object is held by an Owned, which destroys it. Inside this file a failure throws a Failure;
//  each public call returns it as a Result.
//
#include "IrisSlideGpuDevice.hpp"
#include "IrisSlideVulkanOwned.hpp"

#include <concepts>
#include <type_traits>
#include <algorithm>
#include <array>
#include <cstring>
#include <exception>
#include <new>
#include <string>
#include <utility>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

using Iris::Domain;
using Iris::HeadersError;

namespace IrisSlide {
namespace {
// The entry points, as volk declares them: a pointer of each function's own name, loaded at run time. The global ones
// are the process's one Loader's, read-only once it is loaded; an instance's are in its State's InstanceTable and a
// device's in its State's DeviceTable. No entry point is a process-wide variable written per device, which two
// encoders making their devices at once would both write.
#define IRIS_GPU_GLOBAL(X) X(vkCreateInstance) X(vkEnumerateInstanceExtensionProperties) X(vkEnumerateInstanceLayerProperties) \
    X(vkEnumerateInstanceVersion)
#define IRIS_GPU_INSTANCE(X) X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties)            \
    X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceQueueFamilyProperties2)                             \
    X(vkGetPhysicalDeviceMemoryProperties) X(vkEnumerateDeviceExtensionProperties) X(vkCreateDevice) X(vkGetDeviceProcAddr) \
    X(vkCreateDebugUtilsMessengerEXT) X(vkDestroyDebugUtilsMessengerEXT)
#define IRIS_GPU_DEVICE(X) X(vkAllocateCommandBuffers) X(vkAllocateDescriptorSets) X(vkAllocateMemory)                      \
    X(vkBeginCommandBuffer) X(vkBindBufferMemory) X(vkCmdBindDescriptorSets) X(vkCmdBindPipeline) X(vkCmdCopyBuffer)       \
    X(vkCmdDispatch) X(vkCmdPipelineBarrier2) X(vkCmdPushConstants) X(vkCreateBuffer) X(vkCreateCommandPool)              \
    X(vkCreateComputePipelines) X(vkCreateDescriptorPool) X(vkCreateDescriptorSetLayout) X(vkCreatePipelineLayout)        \
    X(vkCreateSemaphore) X(vkCreateShaderModule) X(vkDestroyBuffer) X(vkDestroyCommandPool) X(vkDestroyDescriptorPool)    \
    X(vkDestroyDescriptorSetLayout) X(vkDestroyDevice) X(vkDestroyPipeline) X(vkDestroyPipelineLayout)                    \
    X(vkDestroySemaphore) X(vkDestroyShaderModule) X(vkDeviceWaitIdle) X(vkEndCommandBuffer) X(vkFreeMemory)              \
    X(vkGetBufferMemoryRequirements) X(vkGetDeviceQueue) X(vkGetSemaphoreCounterValue) X(vkMapMemory) X(vkQueueSubmit2)   \
    X(vkResetCommandBuffer) X(vkResetDescriptorPool) X(vkUpdateDescriptorSets) X(vkWaitSemaphores)
#define IRIS_GPU_DECLARE(name) PFN_##name name = nullptr;
/// The Vulkan loader library and its global entry points.
struct Loader {
#if defined(_WIN32)
    using Library = HMODULE;
#else
    using Library = void*;
#endif
    // The loader library, set only once vkGetInstanceProcAddr was found in it, and held for the process: it is never
    // released, because a device still alive while the process exits (one a static or a Python object holds) would
    // then call into an unloaded library.
    Library library = nullptr;
    PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr = nullptr;
    IRIS_GPU_GLOBAL(IRIS_GPU_DECLARE)
};
/// An instance's entry points (volk's instance-level functions).
struct InstanceTable {
    IRIS_GPU_INSTANCE(IRIS_GPU_DECLARE)
};
/// A device's entry points (volk's VolkDeviceTable).
struct DeviceTable {
    IRIS_GPU_DEVICE(IRIS_GPU_DECLARE)
};
#undef IRIS_GPU_DECLARE

/// The system's Vulkan loader and its global entry points; a Loader with no library where there is none.
Loader load_loader () noexcept
{
    Loader loader;
#if defined(_WIN32)
    const HMODULE library = LoadLibraryA("vulkan-1.dll");
    if (library == nullptr) return loader;
    loader.vkGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(reinterpret_cast<void*>(GetProcAddress(library, "vkGetInstanceProcAddr")));
    if (loader.vkGetInstanceProcAddr == nullptr) {
        FreeLibrary(library);
        return loader;
    }
#else
    void* library = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (library == nullptr) library = dlopen("libvulkan.1.dylib", RTLD_NOW | RTLD_LOCAL);
    if (library == nullptr) return loader;
    loader.vkGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(library, "vkGetInstanceProcAddr"));
    if (loader.vkGetInstanceProcAddr == nullptr) {
        dlclose(library);
        return loader;
    }
#endif
    loader.library = library;
#define IRIS_GPU_LOAD(name) loader.name = reinterpret_cast<PFN_##name>(loader.vkGetInstanceProcAddr(nullptr, #name));
    IRIS_GPU_GLOBAL(IRIS_GPU_LOAD)
#undef IRIS_GPU_LOAD
    return loader;
}
/// The process's one Loader, loaded by the first call. A function-local static is initialized exactly once even when
/// two encoders make their devices at once (C++ [stmt.dcl]) and is only read after. Its callers are cold paths,
/// create_gpu_device once an encoder and lent() once an AV1 encoder, so the check the guard adds to each call costs
/// nothing that matters.
const Loader& loader () noexcept
{
    static const Loader loaded = load_loader();
    return loaded;
}
std::uint32_t instance_version () noexcept
{
    std::uint32_t version = VK_API_VERSION_1_0;
    if (loader().vkEnumerateInstanceVersion != nullptr) (void)loader().vkEnumerateInstanceVersion(&version);
    return version;
}
void load_instance_table (InstanceTable& table, VkInstance instance) noexcept
{
#define IRIS_GPU_LOAD(name) table.name = reinterpret_cast<PFN_##name>(loader().vkGetInstanceProcAddr(instance, #name));
    IRIS_GPU_INSTANCE(IRIS_GPU_LOAD)
#undef IRIS_GPU_LOAD
}
void load_device_table (DeviceTable& table, const InstanceTable& instance, VkDevice device) noexcept
{
#define IRIS_GPU_LOAD(name) table.name = reinterpret_cast<PFN_##name>(instance.vkGetDeviceProcAddr(device, #name));
    IRIS_GPU_DEVICE(IRIS_GPU_LOAD)
#undef IRIS_GPU_LOAD
}
} // namespace

namespace {

constexpr std::uint32_t VULKAN_VERSION          = VK_API_VERSION_1_3;
constexpr const char*   VALIDATION_LAYER        = "VK_LAYER_KHRONOS_validation";
/// A portability driver (MoltenVK and KosmicKrisp on macOS) is listed only to an instance that
/// enables this extension and its flag; without them vkCreateInstance returns
/// VK_ERROR_INCOMPATIBLE_DRIVER on a Mac with a GPU (Vulkan specification, VK_KHR_portability_enumeration).
constexpr const char*   PORTABILITY_ENUMERATION = VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME;
/// A device that lists this extension must have it enabled (VK_KHR_portability_subset).
constexpr const char*   PORTABILITY_SUBSET      = "VK_KHR_portability_subset";
constexpr float         QUEUE_PRIORITY          = 1.0F;
/// The descriptor sets one pool of a submission holds before the next pool is used.
constexpr std::uint32_t SETS_A_POOL             = 64;
/// The ticket before any submission: a resource never recorded, a submission never used.
constexpr Ticket        NO_TICKET               = 0;
/// Room for the reason a device is lost, reserved so a noexcept read can record it without allocating.
constexpr std::size_t   LOST_REASON_RESERVE     = 64;
/// The physical device types, most preferred first: a discrete GPU, then an integrated one, then
/// any other (a CPU's software driver among them).
constexpr std::array PREFERENCE{VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU, VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU,
                                VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU, VK_PHYSICAL_DEVICE_TYPE_CPU, VK_PHYSICAL_DEVICE_TYPE_OTHER};

/// A failure inside this file, returned as a Result by the public call it unwinds to.
struct Failure : std::exception {
    HeadersError code;
    std::string  message;
    Failure (HeadersError failed, std::string text) : code(failed), message(std::move(text)) {}
    [[nodiscard]] const char* what () const noexcept override { return message.c_str(); }
};

[[noreturn]] void fail (std::string message)
{
    throw Failure(HeadersError::SIMD_INVALID_ARGUMENT, std::move(message));
}

/// Throws naming `call` and its result unless it succeeded; out of memory is SIMD_ALLOCATION_FAILED.
void check (const char* call, VkResult result)
{
    if (result == VK_SUCCESS) return;
    const bool memory = result == VK_ERROR_OUT_OF_HOST_MEMORY || result == VK_ERROR_OUT_OF_DEVICE_MEMORY;
    throw Failure(memory ? HeadersError::SIMD_ALLOCATION_FAILED : HeadersError::SIMD_INVALID_ARGUMENT,
                  std::string(call) + " returned VkResult " + std::to_string(static_cast<std::int32_t>(result)));
}

/// The public calls' one boundary: runs `body`, returning what it throws as a Result.
template <class Body>
    requires std::invocable<Body&>
Result guarded (const char* call, Body&& body) noexcept
{
    try {
        body();
        return Result::success();
    } catch (const Failure& failure) {
        return Result::failure(Domain::IRIS_HEADERS, failure.code, std::string(call) + ": " + failure.message);
    } catch (const std::bad_alloc&) {
        return Result::failure(Domain::IRIS_HEADERS, HeadersError::SIMD_ALLOCATION_FAILED, std::string(call) + ": out of host memory");
    } catch (...) {
        return Result::failure(Domain::IRIS_HEADERS, HeadersError::SIMD_INVALID_ARGUMENT, std::string(call) + ": an unknown exception");
    }
}

} // namespace

namespace {

/// Every Vulkan object the device makes is held by one (IrisSlideVulkanOwned.hpp), destroyed through the State.
template <class Handle>
using Owned = VulkanOwned<GpuDevice_t::State, Handle>;

} // namespace

struct GpuDevice_t::State {
    struct BufferSlot {
        Owned<VkDeviceMemory> memory;   // declared first, so freed after the buffer
        Owned<VkBuffer>       buffer;
        std::byte*            mapped  = nullptr;  // host-coherent memory, mapped for the buffer's life
        Ticket                used    = NO_TICKET;
        bool                  live    = false;
        bool                  retired = false;
    };
    struct PipelineSlot {
        Owned<VkDescriptorSetLayout> sets;
        Owned<VkPipelineLayout>      layout;
        Owned<VkPipeline>            pipeline;  // declared last, so destroyed first
        std::uint32_t                buffers             = 0;
        std::uint32_t                push_constant_bytes = 0;
        Ticket                       used    = NO_TICKET;
        bool                         live    = false;
        bool                         retired = false;
    };
    /// A submission's objects, reused once its ticket has completed. Its command buffer is freed
    /// with the command pool.
    struct Submission {
        VkCommandBuffer                       commands = VK_NULL_HANDLE;
        std::vector<Owned<VkDescriptorPool>>  pools;
        std::size_t                           pool         = 0;  // the pool sets are taken from now
        std::uint32_t                         sets_in_pool = 0;
        std::vector<std::uint32_t>            staging;           // buffer slots destroyed once it completes
        Ticket                                ticket = NO_TICKET;
    };

    State () = default;
    State (const State&) = delete;
    State& operator= (const State&) = delete;
    State (State&&) = delete;
    State& operator= (State&&) = delete;
    /// Waits for the device to finish (a cold path); then every Owned frees its object, in reverse
    /// order of declaration: the slots and pools, the semaphore and command pool, the device, the
    /// messenger and the instance.
    ~State ();

    InstanceTable                    instance_table{};   // declared first, since the instance's owner destroys it through it
    Owned<VkInstance>                instance;
    Owned<VkDebugUtilsMessengerEXT>  messenger;
    std::uint64_t                    validation_errors = 0;
    VkPhysicalDevice                 physical  = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties memory_types{};
    std::string                      name;
    /// The most storage buffers a shader stage binds on this device (maxPerStageDescriptorStorageBuffers).
    std::uint32_t                    storage_buffers_max = 0;
    DeviceTable                      table{};
    Owned<VkDevice>                  device;
    std::uint32_t                    family    = 0;
    VkQueue                          queue     = VK_NULL_HANDLE;
    /// With encodes_av1: the family that encodes AV1 and its queue, lent to the AV1 tile encoder.
    static constexpr std::uint32_t   NO_FAMILY = ~0U;
    std::uint32_t                    encode_family = NO_FAMILY;
    VkQueue                          encode_queue  = VK_NULL_HANDLE;
    Owned<VkCommandPool>             command_pool;
    Owned<VkSemaphore>               timeline;
    std::vector<BufferSlot>          buffers;
    std::vector<PipelineSlot>        pipelines;
    std::vector<Submission>          submissions;
    /// The submission recording now, an index into `submissions`, if any.
    std::optional<std::size_t>       open;
    /// The ticket the next submission takes, and the last one handed to the GPU.
    Ticket                           next_ticket    = NO_TICKET + 1;
    Ticket                           last_submitted = NO_TICKET;
    /// Why the device is lost, once a read that returns no Result found it so; every later call
    /// that returns a Result fails with it.
    std::string                      lost;  // reserved at creation, so assigning a reason allocates nothing

    /// Destroys one of the device's objects, for the Owned that holds it.
    void destroy (VkInstance handle) const noexcept;
    void destroy (VkDebugUtilsMessengerEXT handle) const noexcept;
    void destroy (VkDevice handle) const noexcept;
    void destroy (VkCommandPool handle) const noexcept;
    void destroy (VkSemaphore handle) const noexcept;
    void destroy (VkBuffer handle) const noexcept;
    void destroy (VkDeviceMemory handle) const noexcept;
    void destroy (VkDescriptorSetLayout handle) const noexcept;
    void destroy (VkPipelineLayout handle) const noexcept;
    void destroy (VkPipeline handle) const noexcept;
    void destroy (VkShaderModule handle) const noexcept;
    void destroy (VkDescriptorPool handle) const noexcept;

    void check_alive () const { if (!lost.empty()) fail("the device was lost: " + lost); }
    [[nodiscard]] Ticket completed () const;
    void release_completed ();
    [[nodiscard]] std::uint32_t make_buffer (std::uint32_t bytes, Memory memory, VkBufferUsageFlags usage);
    [[nodiscard]] Submission& recording ();
    [[nodiscard]] VkDescriptorSet descriptor_set (Submission& submission, VkDescriptorSetLayout layout);
    void barrier (VkCommandBuffer commands, VkPipelineStageFlags2 after, VkAccessFlags2 written) const;
};

void GpuDevice_t::State::destroy (VkInstance handle) const noexcept { instance_table.vkDestroyInstance(handle, nullptr); }
void GpuDevice_t::State::destroy (VkDebugUtilsMessengerEXT handle) const noexcept { instance_table.vkDestroyDebugUtilsMessengerEXT(instance.get(), handle, nullptr); }
void GpuDevice_t::State::destroy (VkDevice handle) const noexcept { table.vkDestroyDevice(handle, nullptr); }
void GpuDevice_t::State::destroy (VkCommandPool handle) const noexcept { table.vkDestroyCommandPool(device.get(), handle, nullptr); }
void GpuDevice_t::State::destroy (VkSemaphore handle) const noexcept { table.vkDestroySemaphore(device.get(), handle, nullptr); }
void GpuDevice_t::State::destroy (VkBuffer handle) const noexcept { table.vkDestroyBuffer(device.get(), handle, nullptr); }
void GpuDevice_t::State::destroy (VkDeviceMemory handle) const noexcept { table.vkFreeMemory(device.get(), handle, nullptr); }
void GpuDevice_t::State::destroy (VkDescriptorSetLayout handle) const noexcept { table.vkDestroyDescriptorSetLayout(device.get(), handle, nullptr); }
void GpuDevice_t::State::destroy (VkPipelineLayout handle) const noexcept { table.vkDestroyPipelineLayout(device.get(), handle, nullptr); }
void GpuDevice_t::State::destroy (VkPipeline handle) const noexcept { table.vkDestroyPipeline(device.get(), handle, nullptr); }
void GpuDevice_t::State::destroy (VkShaderModule handle) const noexcept { table.vkDestroyShaderModule(device.get(), handle, nullptr); }
void GpuDevice_t::State::destroy (VkDescriptorPool handle) const noexcept { table.vkDestroyDescriptorPool(device.get(), handle, nullptr); }

namespace {

using State = GpuDevice_t::State;

VKAPI_ATTR VkBool32 VKAPI_CALL on_validation_message (VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT,
                                                      const VkDebugUtilsMessengerCallbackDataEXT*, void* errors)
{
    // Called on the thread that made the call, the device's one thread.
    if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0) ++*static_cast<std::uint64_t*>(errors);
    return VK_FALSE;
}

/// What a Vulkan two-call enumeration lists.
template <class T, class List>
    requires std::is_invocable_r_v<VkResult, List&, std::uint32_t*, T*>
std::vector<T> listed (const char* call, List&& list)
{
    std::uint32_t count = 0;
    check(call, list(&count, static_cast<T*>(nullptr)));
    std::vector<T> items(count);
    const VkResult filled = list(&count, items.data());
    if (filled != VK_INCOMPLETE) check(call, filled);  // INCOMPLETE: the list grew between the calls; the first `count` stand
    items.resize(count);
    return items;
}

bool lists (const std::vector<VkExtensionProperties>& extensions, const char* name)
{
    return std::ranges::any_of(extensions, [name](const VkExtensionProperties& extension) { return std::strcmp(extension.extensionName, name) == 0; });
}

/// Makes the instance; returns why no device can be made (no loader, no driver), or nothing.
[[nodiscard]] std::string make_instance (State& state, const GpuDeviceDesc& desc)
{
    if (loader().library == nullptr) return "no Vulkan loader on this system";
    if (instance_version() < VULKAN_VERSION) return "the Vulkan loader offers an instance below Vulkan 1.3";
    std::vector<const char*> layers;
    std::vector<const char*> extensions;
    const bool portability = lists(listed<VkExtensionProperties>("vkEnumerateInstanceExtensionProperties",
        [](std::uint32_t* count, VkExtensionProperties* items) { return loader().vkEnumerateInstanceExtensionProperties(nullptr, count, items); }),
        PORTABILITY_ENUMERATION);
    if (portability) extensions.push_back(PORTABILITY_ENUMERATION);
    if (desc.validation) {
        const auto offered = listed<VkLayerProperties>("vkEnumerateInstanceLayerProperties",
            [](std::uint32_t* count, VkLayerProperties* items) { return loader().vkEnumerateInstanceLayerProperties(count, items); });
        const bool has = std::ranges::any_of(offered, [](const VkLayerProperties& layer) { return std::strcmp(layer.layerName, VALIDATION_LAYER) == 0; });
        if (!has) fail(std::string("validation was asked for and ") + VALIDATION_LAYER + " is not installed");
        layers.push_back(VALIDATION_LAYER);
        extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    }
    const VkApplicationInfo application{.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "IrisSlide", .apiVersion = VULKAN_VERSION};
    const VkInstanceCreateInfo info{
        .sType                   = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .flags                   = portability ? VkInstanceCreateFlags{VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR} : VkInstanceCreateFlags{0},
        .pApplicationInfo        = &application,
        .enabledLayerCount       = static_cast<std::uint32_t>(layers.size()),
        .ppEnabledLayerNames     = layers.data(),
        .enabledExtensionCount   = static_cast<std::uint32_t>(extensions.size()),
        .ppEnabledExtensionNames = extensions.data()};
    const VkResult created = loader().vkCreateInstance(&info, nullptr, state.instance.out(state));
    // The loader returns VK_ERROR_INCOMPATIBLE_DRIVER when it finds no driver it can use (Vulkan
    // specification, vkCreateInstance), portability drivers having been asked for above.
    if (created == VK_ERROR_INCOMPATIBLE_DRIVER) return "no Vulkan driver: vkCreateInstance returned VK_ERROR_INCOMPATIBLE_DRIVER";
    check("vkCreateInstance", created);
    load_instance_table(state.instance_table, state.instance.get());
    if (desc.validation) {
        const VkDebugUtilsMessengerCreateInfoEXT messenger{
            .sType           = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
            .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
            .messageType     = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT,
            .pfnUserCallback = on_validation_message,
            .pUserData       = &state.validation_errors};
        check("vkCreateDebugUtilsMessengerEXT", state.instance_table.vkCreateDebugUtilsMessengerEXT(state.instance.get(), &messenger, nullptr, state.messenger.out(state)));
    }
    return {};
}

/// Chooses the most preferred device with Vulkan 1.3 and a compute queue; returns why none fits, or nothing.
/// The queue family of `device` that encodes AV1 (VK_KHR_video_encode_av1), if it has one.
std::optional<std::uint32_t> av1_encode_family (const InstanceTable& instance, VkPhysicalDevice device)
{
    std::uint32_t count = 0;
    instance.vkGetPhysicalDeviceQueueFamilyProperties2(device, &count, nullptr);
    std::vector<VkQueueFamilyVideoPropertiesKHR> video(count, {.sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_VIDEO_PROPERTIES_KHR});
    std::vector<VkQueueFamilyProperties2> families(count, {.sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2});
    for (std::uint32_t family = 0; family < count; ++family) families[family].pNext = &video[family];
    instance.vkGetPhysicalDeviceQueueFamilyProperties2(device, &count, families.data());
    for (std::uint32_t family = 0; family < count; ++family)
        // Transfers too: the open AV1 encoder copies each tile into its source picture on this queue.
        if ((families[family].queueFamilyProperties.queueFlags & VK_QUEUE_VIDEO_ENCODE_BIT_KHR) != 0 &&
            (families[family].queueFamilyProperties.queueFlags & VK_QUEUE_TRANSFER_BIT) != 0 &&
            (video[family].videoCodecOperations & VK_VIDEO_CODEC_OPERATION_ENCODE_AV1_BIT_KHR) != 0)
            return family;
    return std::nullopt;
}

[[nodiscard]] std::string choose_physical_device (State& state, const GpuDeviceDesc& desc)
{
    const auto devices = listed<VkPhysicalDevice>("vkEnumeratePhysicalDevices",
        [&state](std::uint32_t* count, VkPhysicalDevice* items) { return state.instance_table.vkEnumeratePhysicalDevices(state.instance.get(), count, items); });
    std::size_t best = PREFERENCE.size();
    for (const VkPhysicalDevice device : devices) {
        VkPhysicalDeviceProperties properties{};
        state.instance_table.vkGetPhysicalDeviceProperties(device, &properties);
        const auto rank = static_cast<std::size_t>(std::ranges::find(PREFERENCE, properties.deviceType) - PREFERENCE.begin());
        if (properties.apiVersion < VULKAN_VERSION || rank >= best) continue;
        const auto families = listed<VkQueueFamilyProperties>("vkGetPhysicalDeviceQueueFamilyProperties",
            [&state, device](std::uint32_t* count, VkQueueFamilyProperties* items) {
                state.instance_table.vkGetPhysicalDeviceQueueFamilyProperties(device, count, items);
                return VK_SUCCESS;
            });
        const auto compute = std::ranges::find_if(families, [](const VkQueueFamilyProperties& family) { return (family.queueFlags & VK_QUEUE_COMPUTE_BIT) != 0; });
        if (compute == families.end()) continue;
        const std::optional<std::uint32_t> encode = desc.encodes_av1 ? av1_encode_family(state.instance_table, device) : std::nullopt;
        if (desc.encodes_av1 && (!encode.has_value() || *encode == static_cast<std::uint32_t>(compute - families.begin()))) continue;
        state.encode_family = encode.value_or(State::NO_FAMILY);
        best           = rank;
        state.physical = device;
        state.family   = static_cast<std::uint32_t>(compute - families.begin());
        state.name     = properties.deviceName;
        state.storage_buffers_max = properties.limits.maxPerStageDescriptorStorageBuffers;
    }
    if (state.physical == VK_NULL_HANDLE) {
        return "no Vulkan device: " + std::to_string(devices.size()) + " physical devices, none with Vulkan 1.3 and a compute queue" +
               (desc.encodes_av1 ? std::string(" and a queue family of its own that encodes AV1") : std::string());
    }
    state.instance_table.vkGetPhysicalDeviceMemoryProperties(state.physical, &state.memory_types);
    return {};
}


void make_device (State& state, const GpuDeviceDesc& desc)
{
    VkPhysicalDeviceVulkan13Features features13{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, .synchronization2 = VK_TRUE};
    VkPhysicalDeviceVulkan12Features features12{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .pNext = &features13, .timelineSemaphore = VK_TRUE};
    VkPhysicalDeviceVideoEncodeAV1FeaturesKHR av1{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VIDEO_ENCODE_AV1_FEATURES_KHR, .pNext = &features12,
                                                  .videoEncodeAV1 = VK_TRUE};
    const std::array<VkDeviceQueueCreateInfo, 2> queues{
        VkDeviceQueueCreateInfo{.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = state.family, .queueCount = 1, .pQueuePriorities = &QUEUE_PRIORITY},
        VkDeviceQueueCreateInfo{.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = state.encode_family, .queueCount = 1, .pQueuePriorities = &QUEUE_PRIORITY}};
    std::vector<const char*> extensions;
    const auto offered = listed<VkExtensionProperties>("vkEnumerateDeviceExtensionProperties",
        [&state](std::uint32_t* count, VkExtensionProperties* items) { return state.instance_table.vkEnumerateDeviceExtensionProperties(state.physical, nullptr, count, items); });
    if (lists(offered, PORTABILITY_SUBSET)) extensions.push_back(PORTABILITY_SUBSET);
    if (desc.encodes_av1)
        for (const char* name : {VK_KHR_VIDEO_QUEUE_EXTENSION_NAME, VK_KHR_VIDEO_ENCODE_QUEUE_EXTENSION_NAME, VK_KHR_VIDEO_ENCODE_AV1_EXTENSION_NAME})
            extensions.push_back(name);
    const VkDeviceCreateInfo info{.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = desc.encodes_av1 ? static_cast<const void*>(&av1) : &features12,
                                  .queueCreateInfoCount = desc.encodes_av1 ? 2U : 1U, .pQueueCreateInfos = queues.data(),
                                  .enabledExtensionCount = static_cast<std::uint32_t>(extensions.size()), .ppEnabledExtensionNames = extensions.data()};
    VkDevice device = VK_NULL_HANDLE;
    check("vkCreateDevice", state.instance_table.vkCreateDevice(state.physical, &info, nullptr, &device));
    load_device_table(state.table, state.instance_table, device);  // the table first, since the owner destroys the device through it
    *state.device.out(state) = device;
    state.table.vkGetDeviceQueue(device, state.family, 0, &state.queue);
    if (desc.encodes_av1) state.table.vkGetDeviceQueue(device, state.encode_family, 0, &state.encode_queue);
    const VkCommandPoolCreateInfo pool{.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = state.family};
    check("vkCreateCommandPool", state.table.vkCreateCommandPool(device, &pool, nullptr, state.command_pool.out(state)));
    const VkSemaphoreTypeCreateInfo timeline{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE, .initialValue = NO_TICKET};
    const VkSemaphoreCreateInfo semaphore{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &timeline};
    check("vkCreateSemaphore", state.table.vkCreateSemaphore(device, &semaphore, nullptr, state.timeline.out(state)));
}

// MemoryFlags names Vulkan's memory property bits (IrisSlideVulkanOwned.hpp), each held equal to Vulkan's here, for this
// file and IrisSlideVulkanVideo.cpp, which are compiled together.
static_assert(static_cast<VkMemoryPropertyFlags>(MemoryFlags::DEVICE_LOCAL) == VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
static_assert(static_cast<VkMemoryPropertyFlags>(MemoryFlags::HOST_VISIBLE) == VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
static_assert(static_cast<VkMemoryPropertyFlags>(MemoryFlags::HOST_COHERENT) == VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
static_assert(static_cast<VkMemoryPropertyFlags>(MemoryFlags::HOST_CACHED) == VK_MEMORY_PROPERTY_HOST_CACHED_BIT);

/// The first memory type of `allowed` with every flag of `required`, preferring one with `preferred` too.
std::uint32_t memory_type (const VkPhysicalDeviceMemoryProperties& types, std::uint32_t allowed, MemoryFlags required, MemoryFlags preferred)
{
    const std::optional<std::uint32_t> found = memory_type_of(types, allowed, required, preferred);
    if (!found.has_value())
        fail("no memory type with property flags " + std::to_string(static_cast<std::uint32_t>(required)) + " among the buffer's allowed types " +
             std::to_string(allowed));
    return *found;
}

} // namespace

// --- State ------------------------------------------------------------------------------------------

GpuDevice_t::State::~State ()
{
    if (device.get() == VK_NULL_HANDLE) return;
    table.vkDeviceWaitIdle(device.get());  // nothing is destroyed while the GPU may use it
}

Ticket GpuDevice_t::State::completed () const
{
    std::uint64_t value = 0;
    check("vkGetSemaphoreCounterValue", table.vkGetSemaphoreCounterValue(device.get(), timeline.get(), &value));
    return value;
}

void GpuDevice_t::State::release_completed ()
{
    const Ticket done = completed();
    for (BufferSlot& slot : buffers) {
        if (slot.retired && slot.used <= done) slot = BufferSlot{};
    }
    for (PipelineSlot& slot : pipelines) {
        if (slot.retired && slot.used <= done) slot = PipelineSlot{};
    }
    for (std::size_t at = 0; at < submissions.size(); ++at) {
        Submission& submission = submissions[at];
        if (submission.ticket > done || open == at) continue;
        for (const std::uint32_t slot : submission.staging) buffers[slot] = BufferSlot{};
        submission.staging.clear();
    }
}

std::uint32_t GpuDevice_t::State::make_buffer (std::uint32_t bytes, Memory memory, VkBufferUsageFlags usage)
{
    BufferSlot made{.live = true};
    const VkBufferCreateInfo info{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = bytes, .usage = usage, .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    check("vkCreateBuffer", table.vkCreateBuffer(device.get(), &info, nullptr, made.buffer.out(*this)));
    VkMemoryRequirements needs{};
    table.vkGetBufferMemoryRequirements(device.get(), made.buffer.get(), &needs);
    const bool host = memory == Memory::HOST_COHERENT;
    const MemoryFlags required  = host ? MemoryFlags::HOST_VISIBLE | MemoryFlags::HOST_COHERENT : MemoryFlags::NONE;
    const MemoryFlags preferred = host ? required | MemoryFlags::HOST_CACHED : MemoryFlags::DEVICE_LOCAL;
    const VkMemoryAllocateInfo allocation{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = needs.size,
                                          .memoryTypeIndex = memory_type(memory_types, needs.memoryTypeBits, required, preferred)};
    check("vkAllocateMemory", table.vkAllocateMemory(device.get(), &allocation, nullptr, made.memory.out(*this)));
    check("vkBindBufferMemory", table.vkBindBufferMemory(device.get(), made.buffer.get(), made.memory.get(), 0));
    if (host) {
        void* mapped = nullptr;
        check("vkMapMemory", table.vkMapMemory(device.get(), made.memory.get(), 0, VK_WHOLE_SIZE, 0, &mapped));
        made.mapped = static_cast<std::byte*>(mapped);  // unmapped when its memory is freed
    }
    const auto free = std::ranges::find_if(buffers, [](const BufferSlot& slot) { return !slot.live; });
    const auto slot = static_cast<std::uint32_t>(free - buffers.begin());
    if (free == buffers.end()) buffers.emplace_back();
    buffers[slot] = std::move(made);
    return slot;
}

GpuDevice_t::State::Submission& GpuDevice_t::State::recording ()
{
    if (open.has_value()) return submissions[*open];
    release_completed();
    const Ticket done = completed();
    auto reusable = std::ranges::find_if(submissions, [done](const Submission& submission) { return submission.ticket <= done; });
    if (reusable == submissions.end()) {
        Submission made;
        const VkCommandBufferAllocateInfo info{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = command_pool.get(),
                                               .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
        check("vkAllocateCommandBuffers", table.vkAllocateCommandBuffers(device.get(), &info, &made.commands));
        submissions.push_back(std::move(made));
        reusable = submissions.end() - 1;
    }
    Submission& submission = *reusable;
    for (const Owned<VkDescriptorPool>& pool : submission.pools) check("vkResetDescriptorPool", table.vkResetDescriptorPool(device.get(), pool.get(), 0));
    submission.pool         = 0;
    submission.sets_in_pool = 0;
    check("vkResetCommandBuffer", table.vkResetCommandBuffer(submission.commands, 0));
    const VkCommandBufferBeginInfo begin{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    check("vkBeginCommandBuffer", table.vkBeginCommandBuffer(submission.commands, &begin));
    submission.ticket = next_ticket;
    open = static_cast<std::size_t>(reusable - submissions.begin());
    return submission;
}

VkDescriptorSet GpuDevice_t::State::descriptor_set (Submission& submission, VkDescriptorSetLayout layout)
{
    if (submission.sets_in_pool == SETS_A_POOL) {
        ++submission.pool;
        submission.sets_in_pool = 0;
    }
    if (submission.pool == submission.pools.size()) {
        const VkDescriptorPoolSize size{.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = SETS_A_POOL * BUFFERS_MAX};
        const VkDescriptorPoolCreateInfo info{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = SETS_A_POOL, .poolSizeCount = 1, .pPoolSizes = &size};
        Owned<VkDescriptorPool> pool;
        check("vkCreateDescriptorPool", table.vkCreateDescriptorPool(device.get(), &info, nullptr, pool.out(*this)));
        submission.pools.push_back(std::move(pool));
    }
    const VkDescriptorSetAllocateInfo info{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = submission.pools[submission.pool].get(),
                                           .descriptorSetCount = 1, .pSetLayouts = &layout};
    VkDescriptorSet set = VK_NULL_HANDLE;
    check("vkAllocateDescriptorSets", table.vkAllocateDescriptorSets(device.get(), &info, &set));
    ++submission.sets_in_pool;
    return set;
}

void GpuDevice_t::State::barrier (VkCommandBuffer commands, VkPipelineStageFlags2 after, VkAccessFlags2 written) const
{
    const VkMemoryBarrier2 memory{.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                                  .srcStageMask  = after,
                                  .srcAccessMask = written,
                                  .dstStageMask  = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_2_HOST_BIT,
                                  .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_HOST_READ_BIT};
    const VkDependencyInfo dependency{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &memory};
    table.vkCmdPipelineBarrier2(commands, &dependency);
}

// --- Resources --------------------------------------------------------------------------------------

GpuDevice_t::Resource::Resource (GpuDevice device, Kind kind, std::uint32_t slot) noexcept
    : _device(std::move(device)), _kind(kind), _slot(slot) {}

GpuDevice_t::Resource::Resource (Resource&& other) noexcept
    : _device(std::move(other._device)), _kind(other._kind), _slot(other._slot) {}

GpuDevice_t::Resource& GpuDevice_t::Resource::operator= (Resource&& other) noexcept
{
    if (this == &other) return *this;
    retire();
    _device = std::move(other._device);
    _kind   = other._kind;
    _slot   = other._slot;
    return *this;
}

GpuDevice_t::Resource::~Resource () { retire(); }

void GpuDevice_t::Resource::retire () noexcept
{
    if (_device == nullptr) return;  // moved from
    State& state = *_device->_state;
    switch (_kind) {
        case Kind::BUFFER:   state.buffers[_slot].retired = true; break;
        case Kind::PIPELINE: state.pipelines[_slot].retired = true; break;
    }
    _device.reset();  // last of all: the device may go with it, freeing the slot
}

// --- The device -------------------------------------------------------------------------------------

namespace {
/// Fails unless `buffer` was made by `device`.
void require_own (const GpuDevice_t& device, const GpuDevice_t::Buffer& buffer, const GpuDevice& owner)
{
    if (owner.get() != &device) fail("a buffer of " + std::to_string(buffer.bytes()) + " bytes made by another device");
}
} // namespace

Result create_gpu_device (const GpuDeviceDesc& desc, GpuDevice& device) noexcept
{
    std::string absent;
    const Result made = guarded("create_gpu_device", [&desc, &device, &absent] {
        device.reset();
        auto state = std::make_unique<GpuDevice_t::State>();  // frees what is made so far if a step throws
        absent = make_instance(*state, desc);
        if (absent.empty()) absent = choose_physical_device(*state, desc);
        if (!absent.empty()) return;
        make_device(*state, desc);
        state->lost.reserve(LOST_REASON_RESERVE);
        device = std::make_shared<GpuDevice_t>(GpuDevice_t::Key{}, std::move(state));
    });
    if (made.failed() || absent.empty()) return made;
    return Result::warning(Domain::IRIS_HEADERS, HeadersError::SIMD_INVALID_ARGUMENT, "create_gpu_device: " + absent + "; no device made");
}

GpuDevice_t::GpuDevice_t (Key, std::unique_ptr<State> state) noexcept : _state(std::move(state)) {}

GpuDevice_t::~GpuDevice_t () = default;

Result GpuDevice_t::create_pipeline (const PipelineDesc& desc, std::optional<Pipeline>& pipeline) noexcept
{
    return guarded("create_pipeline", [this, &desc, &pipeline] {
        State& state = *_state;
        state.check_alive();
        if (desc.spirv.empty() || desc.entry.empty()) {
            fail("a pipeline of " + std::to_string(desc.spirv.size()) + " SPIR-V words and an entry point of " + std::to_string(desc.entry.size()) + " characters");
        }
        const std::uint32_t buffers_max = std::min(BUFFERS_MAX, state.storage_buffers_max);
        if (desc.buffers > buffers_max) fail("a pipeline of " + std::to_string(desc.buffers) + " buffers, past this device's " + std::to_string(buffers_max));
        if (desc.push_constant_bytes > PUSH_CONSTANT_BYTES_MAX || desc.push_constant_bytes % WORD_BYTES != 0) {
            fail("a pipeline of " + std::to_string(desc.push_constant_bytes) + " push-constant bytes, not whole words up to " + std::to_string(PUSH_CONSTANT_BYTES_MAX));
        }
        State::PipelineSlot made{.buffers = desc.buffers, .push_constant_bytes = desc.push_constant_bytes, .live = true};
        std::array<VkDescriptorSetLayoutBinding, BUFFERS_MAX> bindings{};
        for (std::uint32_t at = 0; at < desc.buffers; ++at) {
            bindings[at] = {.binding = FIRST_BUFFER_BINDING + at, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                            .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT};
        }
        const VkDescriptorSetLayoutCreateInfo sets{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = desc.buffers, .pBindings = bindings.data()};
        check("vkCreateDescriptorSetLayout", state.table.vkCreateDescriptorSetLayout(state.device.get(), &sets, nullptr, made.sets.out(state)));
        const VkPushConstantRange push{.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .offset = 0, .size = desc.push_constant_bytes};
        const VkDescriptorSetLayout set_layout = made.sets.get();
        const VkPipelineLayoutCreateInfo layout{.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &set_layout,
                                                .pushConstantRangeCount = desc.push_constant_bytes > 0 ? 1U : 0U, .pPushConstantRanges = &push};
        check("vkCreatePipelineLayout", state.table.vkCreatePipelineLayout(state.device.get(), &layout, nullptr, made.layout.out(state)));
        Owned<VkShaderModule> module;  // the pipeline keeps what it needs of it
        const VkShaderModuleCreateInfo code{.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = desc.spirv.size_bytes(), .pCode = desc.spirv.data()};
        check("vkCreateShaderModule", state.table.vkCreateShaderModule(state.device.get(), &code, nullptr, module.out(state)));
        const std::string entry(desc.entry);  // Vulkan reads it null-terminated
        const VkComputePipelineCreateInfo info{
            .sType  = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .stage  = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = module.get(), .pName = entry.c_str()},
            .layout = made.layout.get()};
        check("vkCreateComputePipelines", state.table.vkCreateComputePipelines(state.device.get(), VK_NULL_HANDLE, 1, &info, nullptr, made.pipeline.out(state)));
        const auto free = std::ranges::find_if(state.pipelines, [](const State::PipelineSlot& slot) { return !slot.live; });
        const auto slot = static_cast<std::uint32_t>(free - state.pipelines.begin());
        if (free == state.pipelines.end()) state.pipelines.emplace_back();
        state.pipelines[slot] = std::move(made);
        pipeline.emplace(Pipeline(shared_from_this(), slot));
    });
}

Result GpuDevice_t::create_buffer (const BufferDesc& desc, std::optional<Buffer>& buffer) noexcept
{
    return guarded("create_buffer", [this, &desc, &buffer] {
        _state->check_alive();
        if (desc.bytes == 0 || desc.bytes % WORD_BYTES != 0) fail("a buffer of " + std::to_string(desc.bytes) + " bytes, not a positive number of whole words");
        constexpr VkBufferUsageFlags USAGE = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        const std::uint32_t slot = _state->make_buffer(desc.bytes, desc.memory, USAGE);
        buffer.emplace(Buffer(shared_from_this(), slot, desc.bytes, desc.memory));
    });
}

Result GpuDevice_t::write_buffer (const Buffer& buffer, std::size_t offset, std::span<const std::byte> bytes) noexcept
{
    return guarded("write_buffer", [this, &buffer, offset, bytes] {
        State& state = *_state;
        state.check_alive();
        require_own(*this, buffer, buffer._device);
        if (bytes.empty() || bytes.size() % WORD_BYTES != 0 || offset % WORD_BYTES != 0 || offset + bytes.size() > buffer.bytes()) {
            fail(std::to_string(bytes.size()) + " bytes at offset " + std::to_string(offset) + " of a buffer of " + std::to_string(buffer.bytes()) +
                 " bytes: not whole words inside it");
        }
        State::Submission& submission = state.recording();
        const std::uint32_t staging = state.make_buffer(static_cast<std::uint32_t>(bytes.size()), Memory::HOST_COHERENT, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
        submission.staging.push_back(staging);
        std::memcpy(state.buffers[staging].mapped, bytes.data(), bytes.size());
        const VkBufferCopy region{.srcOffset = 0, .dstOffset = offset, .size = bytes.size()};
        state.table.vkCmdCopyBuffer(submission.commands, state.buffers[staging].buffer.get(), state.buffers[buffer._slot].buffer.get(), 1, &region);
        state.barrier(submission.commands, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
        state.buffers[buffer._slot].used = submission.ticket;
    });
}

Result GpuDevice_t::copy_buffer (const Buffer& from, const Buffer& to) noexcept
{
    return copy_buffer(from, 0, to, 0, from.bytes());
}

Result GpuDevice_t::copy_buffer (const Buffer& from, std::size_t from_offset, const Buffer& to, std::size_t to_offset, std::size_t bytes) noexcept
{
    return guarded("copy_buffer", [this, &from, from_offset, &to, to_offset, bytes] {
        State& state = *_state;
        state.check_alive();
        require_own(*this, from, from._device);
        require_own(*this, to, to._device);
        if (&from == &to || from._slot == to._slot) fail("a copy of a buffer of " + std::to_string(from.bytes()) + " bytes onto itself");
        if (bytes == 0 || from_offset + bytes > from.bytes() || to_offset + bytes > to.bytes())
            fail("a copy of " + std::to_string(bytes) + " bytes from byte " + std::to_string(from_offset) + " of a buffer of " +
                 std::to_string(from.bytes()) + " to byte " + std::to_string(to_offset) + " of a buffer of " + std::to_string(to.bytes()));
        State::Submission& submission = state.recording();
        const VkBufferCopy region{.srcOffset = from_offset, .dstOffset = to_offset, .size = bytes};
        state.table.vkCmdCopyBuffer(submission.commands, state.buffers[from._slot].buffer.get(), state.buffers[to._slot].buffer.get(), 1, &region);
        state.barrier(submission.commands, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
        state.buffers[from._slot].used = submission.ticket;
        state.buffers[to._slot].used   = submission.ticket;
    });
}

Result GpuDevice_t::dispatch (const Dispatch<GpuDevice_t>& dispatch) noexcept
{
    return guarded("dispatch", [this, &dispatch] {
        State& state = *_state;
        state.check_alive();
        if (dispatch.pipeline._device.get() != this) fail("a pipeline made by another device");
        State::PipelineSlot& pipeline = state.pipelines[dispatch.pipeline._slot];
        if (dispatch.buffers.size() != pipeline.buffers) {
            fail(std::to_string(dispatch.buffers.size()) + " buffers for a pipeline that binds " + std::to_string(pipeline.buffers));
        }
        for (std::size_t at = 0; at < dispatch.buffers.size(); ++at) {
            if (dispatch.buffers[at] == nullptr) fail("no buffer at binding " + std::to_string(FIRST_BUFFER_BINDING + at));
            require_own(*this, *dispatch.buffers[at], dispatch.buffers[at]->_device);
        }
        if (dispatch.push_constants.size() != pipeline.push_constant_bytes) {
            fail(std::to_string(dispatch.push_constants.size()) + " push-constant bytes for a pipeline of " + std::to_string(pipeline.push_constant_bytes));
        }
        for (std::size_t axis = 0; axis < dispatch.groups.size(); ++axis) {
            if (dispatch.groups[axis] >= 1 && dispatch.groups[axis] <= WORKGROUPS_MAX) continue;
            fail(std::to_string(dispatch.groups[axis]) + " workgroups along axis " + std::to_string(axis) + ", outside 1 to " + std::to_string(WORKGROUPS_MAX));
        }
        State::Submission& submission = state.recording();
        const VkDescriptorSet set = state.descriptor_set(submission, pipeline.sets.get());
        std::array<VkDescriptorBufferInfo, BUFFERS_MAX> described{};
        std::array<VkWriteDescriptorSet, BUFFERS_MAX> writes{};
        for (std::uint32_t at = 0; at < pipeline.buffers; ++at) {
            State::BufferSlot& bound = state.buffers[dispatch.buffers[at]->_slot];
            bound.used    = submission.ticket;
            described[at] = {.buffer = bound.buffer.get(), .offset = 0, .range = VK_WHOLE_SIZE};
            writes[at]    = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = FIRST_BUFFER_BINDING + at,
                             .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &described[at]};
        }
        state.table.vkUpdateDescriptorSets(state.device.get(), pipeline.buffers, writes.data(), 0, nullptr);
        state.table.vkCmdBindPipeline(submission.commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline.pipeline.get());
        state.table.vkCmdBindDescriptorSets(submission.commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline.layout.get(), 0, 1, &set, 0, nullptr);
        if (!dispatch.push_constants.empty()) {
            state.table.vkCmdPushConstants(submission.commands, pipeline.layout.get(), VK_SHADER_STAGE_COMPUTE_BIT, 0,
                                           static_cast<std::uint32_t>(dispatch.push_constants.size()), dispatch.push_constants.data());
        }
        state.table.vkCmdDispatch(submission.commands, dispatch.groups[0], dispatch.groups[1], dispatch.groups[2]);
        state.barrier(submission.commands, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
        pipeline.used = submission.ticket;
    });
}

Result GpuDevice_t::submit (Ticket& ticket) noexcept
{
    return guarded("submit", [this, &ticket] {
        State& state = *_state;
        state.check_alive();
        if (!state.open.has_value()) {
            ticket = state.last_submitted;
            return;
        }
        State::Submission& submission = state.submissions[*state.open];
        state.open.reset();
        check("vkEndCommandBuffer", state.table.vkEndCommandBuffer(submission.commands));
        const VkCommandBufferSubmitInfo commands{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = submission.commands};
        const VkSemaphoreSubmitInfo signal{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = state.timeline.get(), .value = submission.ticket,
                                           .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
        const VkSubmitInfo2 info{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .commandBufferInfoCount = 1, .pCommandBufferInfos = &commands,
                                 .signalSemaphoreInfoCount = 1, .pSignalSemaphoreInfos = &signal};
        check("vkQueueSubmit2", state.table.vkQueueSubmit2(state.queue, 1, &info, VK_NULL_HANDLE));
        state.last_submitted = submission.ticket;
        ++state.next_ticket;
        ticket = state.last_submitted;
    });
}

bool GpuDevice_t::is_complete (Ticket ticket) noexcept
{
    if (!_state->lost.empty()) return false;
    try {
        return _state->completed() >= ticket;
    } catch (const Failure&) {
        _state->lost = "a read of the device's progress failed";  // reported by the next call that returns a Result
        return false;
    }
}

void GpuDevice_t::poll () noexcept
{
    try {
        if (_state->lost.empty()) _state->release_completed();
    } catch (const Failure&) {
        _state->lost = "a read of the device's progress failed";  // reported by the next call that returns a Result
    }
}

Result GpuDevice_t::mapped (const Buffer& buffer, std::span<const std::byte>& bytes) noexcept
{
    std::span<std::byte> writable;
    const Result result = mapped(buffer, writable);
    bytes = writable;
    return result;
}

Result GpuDevice_t::mapped (const Buffer& buffer, std::span<std::byte>& bytes) noexcept
{
    return guarded("mapped", [this, &buffer, &bytes] {
        _state->check_alive();
        require_own(*this, buffer, buffer._device);
        if (buffer.memory() != Memory::HOST_COHERENT) fail("a device-local buffer of " + std::to_string(buffer.bytes()) + " bytes, which the host cannot reach");
        bytes = std::span<std::byte>(_state->buffers[buffer._slot].mapped, buffer.bytes());
    });
}

Result GpuDevice_t::flush (std::chrono::nanoseconds bound) noexcept
{
    bool complete = false;
    const Result waited = wait(_state->last_submitted, bound, complete);
    if (waited.failed() || complete) return waited;
    return Result::failure(Domain::IRIS_HEADERS, HeadersError::SIMD_INVALID_ARGUMENT,
                           "flush: ticket " + std::to_string(_state->last_submitted) + " not complete after " + std::to_string(bound.count()) + " ns");
}

Result GpuDevice_t::wait (Ticket ticket, std::chrono::nanoseconds bound, bool& complete) noexcept
{
    complete = false;
    return guarded("wait", [this, ticket, bound, &complete] {
        State& state = *_state;
        state.check_alive();
        const VkSemaphore timeline = state.timeline.get();
        const VkSemaphoreWaitInfo wait{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, .semaphoreCount = 1, .pSemaphores = &timeline,
                                       .pValues = &ticket};
        const VkResult waited = state.table.vkWaitSemaphores(state.device.get(), &wait, static_cast<std::uint64_t>(std::max(bound.count(), std::int64_t{0})));
        if (waited == VK_TIMEOUT) return;   // not yet: no failure (complete stays false)
        check("vkWaitSemaphores", waited);
        complete = true;
        state.release_completed();
    });
}

std::string_view GpuDevice_t::name () const noexcept { return _state->name; }

GpuDevice_t::LentVulkan GpuDevice_t::lent () const noexcept
{
    if (_state->encode_family == State::NO_FAMILY) return {};
    return {.instance = _state->instance.get(), .physical_device = _state->physical, .device = _state->device.get(),
            .get_instance_proc_addr = reinterpret_cast<void*>(loader().vkGetInstanceProcAddr), .encode_family = _state->encode_family,
            .encode_queue = _state->encode_queue};
}

std::uint64_t GpuDevice_t::validation_errors () const noexcept { return _state->validation_errors; }

} // namespace IrisSlide
