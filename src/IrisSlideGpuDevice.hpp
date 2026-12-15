//
//  IrisSlideGpuDevice.hpp
//  RTM Encode_37
//  Iris
//
//  The open build's stripped-down GPU device: Iris-Slide's own, for its use alone, made where no parent build
//  supplies a device of its own. One
//  Vulkan device, loaded at run time, that runs Iris-HTJ2K's GPU stages (it offers the operations of
//  Iris::Htj2k::ComputeDevice) and, made with encodes_av1, lends its AV1 encode queue to the open AV1 tile encoder,
//  so the open build opens one device for both.
//
//  Moved 2026-12-13 from Iris-HTJ2K (its src/IrisHtj2kVulkan.cpp, where it was the rudimentary device; DeviceQuestion_8
//  amended there: the consumer supplies the device), loaded through Iris-Slide's own entry-point tables instead of
//  volk, and given the AV1 encode queue.
//
#ifndef IrisSlideGpuDevice_hpp
#define IrisSlideGpuDevice_hpp

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include <IrisTypes.hpp>
#include <IrisHtj2kDevice.hpp>   // the operations a device offers, and their types


namespace IrisSlide {
using Iris::Result;
using Iris::Htj2k::BufferDesc;
using Iris::Htj2k::Dispatch;
using Iris::Htj2k::Memory;
using Iris::Htj2k::PipelineDesc;
/// A submission's place in the device's order: submissions complete in the order they were made, so one ticket complete
/// means every earlier one is (Iris-Slide's own since 2026-12-14; Iris-HTJ2K's stages name no queue).
using Ticket = std::uint64_t;
using Iris::Htj2k::BUFFERS_MAX;
using Iris::Htj2k::FIRST_BUFFER_BINDING;
using Iris::Htj2k::PUSH_CONSTANT_BYTES_MAX;
using Iris::Htj2k::WORD_BYTES;
using Iris::Htj2k::WORKGROUPS_MAX;

/// What a GpuDevice is made with. `validation` enables the Khronos validation layer and counts
/// the errors it reports (validation_errors); creation fails naming the layer when it is absent.
struct GpuDeviceDesc {
    bool validation = false;
    /// A device that encodes AV1 too (VK_KHR_video_encode_av1): the GPU chosen has a queue family that does, and its
    /// queue is lent to the AV1 tile encoder (lent()), so the open build opens one device for both.
    bool encodes_av1 = false;
};

class GpuDevice_t;
/// The device, held by every caller and by every resource it made, so it outlives the last of them.
using GpuDevice = std::shared_ptr<GpuDevice_t>;

/**
 * @brief A device on the system's Vulkan loader, loaded at run time: a discrete GPU first, then
 * an integrated one, then any other with Vulkan 1.3 and a compute queue. Any thread, several at once: the
 * loader is loaded once for the process, and each device holds its own instance's and device's entry points.
 * @return Success with `device` made. A warning with `device` empty when the system has no Vulkan
 * loader, no driver, or no device with Vulkan 1.3 and a compute queue: an expected outcome, on
 * which the caller runs the CPU kernels; its message says which. A failure, with `device` empty,
 * naming the validation layer asked for and absent, or the Vulkan call that failed, with
 * HeadersError::SIMD_INVALID_ARGUMENT, or SIMD_ALLOCATION_FAILED when out of memory.
 */
[[nodiscard]] Result create_gpu_device (const GpuDeviceDesc& desc, GpuDevice& device) noexcept;

/**
 * @brief The rudimentary device: one compute queue, plain submissions, one memory allocation a
 * buffer (so at most the driver's maxMemoryAllocationCount buffers live at once, at least 4096). It
 * offers ComputeDevice's operations and nothing more. One thread uses it at a time.
 */
class GpuDevice_t : public std::enable_shared_from_this<GpuDevice_t> {
    struct Key {
        explicit Key () = default;
    };
public:
    /// The device's Vulkan objects, defined in src/IrisSlideGpuDevice.cpp, where Vulkan is included.
    struct State;

    /// What a buffer and a pipeline share: their device, held so it outlives them, and their slot
    /// in it, retired when the handle goes and destroyed once the GPU has finished every
    /// submission that used it.
    class Resource {
    public:
        Resource (const Resource&) = delete;
        Resource& operator= (const Resource&) = delete;
        Resource (Resource&& other) noexcept;
        Resource& operator= (Resource&& other) noexcept;
        ~Resource ();
    protected:
        enum class Kind : std::uint8_t { BUFFER, PIPELINE };
        Resource (GpuDevice device, Kind kind, std::uint32_t slot) noexcept;
    private:
        friend class GpuDevice_t;
        void retire () noexcept;
        GpuDevice  _device;
        Kind          _kind = Kind::BUFFER;
        std::uint32_t _slot = 0;
    };

    class Buffer : public Resource {
    public:
        [[nodiscard]] std::uint32_t bytes () const noexcept { return _bytes; }
        [[nodiscard]] Memory memory () const noexcept { return _memory; }
    private:
        friend class GpuDevice_t;
        Buffer (GpuDevice device, std::uint32_t slot, std::uint32_t bytes, Memory memory) noexcept
            : Resource(std::move(device), Kind::BUFFER, slot), _bytes(bytes), _memory(memory) {}
        std::uint32_t _bytes  = 0;
        Memory        _memory = Memory::DEVICE_LOCAL;
    };

    class Pipeline : public Resource {
    private:
        friend class GpuDevice_t;
        Pipeline (GpuDevice device, std::uint32_t slot) noexcept : Resource(std::move(device), Kind::PIPELINE, slot) {}
    };

    GpuDevice_t (Key key, std::unique_ptr<State> state) noexcept;
    GpuDevice_t (const GpuDevice_t&) = delete;
    GpuDevice_t& operator= (const GpuDevice_t&) = delete;
    GpuDevice_t (GpuDevice_t&&) = delete;
    GpuDevice_t& operator= (GpuDevice_t&&) = delete;
    /// Runs once the last owner and the last resource are gone: waits for the GPU to finish (a
    /// cold path), then frees every Vulkan object. Work recorded and never submitted is dropped.
    ~GpuDevice_t ();

    [[nodiscard]] Result create_pipeline (const PipelineDesc& desc, std::optional<Pipeline>& pipeline) noexcept;
    [[nodiscard]] Result create_buffer (const BufferDesc& desc, std::optional<Buffer>& buffer) noexcept;
    [[nodiscard]] Result write_buffer (const Buffer& buffer, std::size_t offset, std::span<const std::byte> bytes) noexcept;
    [[nodiscard]] Result copy_buffer (const Buffer& from, const Buffer& to) noexcept;
    /// RTM Encode_36: `bytes` of `from` at `from_offset` copied to `to` at `to_offset`, recorded as copy_buffer is.
    [[nodiscard]] Result copy_buffer (const Buffer& from, std::size_t from_offset, const Buffer& to, std::size_t to_offset, std::size_t bytes) noexcept;
    [[nodiscard]] Result dispatch (const Dispatch<GpuDevice_t>& dispatch) noexcept;
    [[nodiscard]] Result submit (Ticket& ticket) noexcept;
    [[nodiscard]] bool is_complete (Ticket ticket) noexcept;
    void poll () noexcept;
    [[nodiscard]] Result mapped (const Buffer& buffer, std::span<const std::byte>& bytes) noexcept;
    /// RTM Encode_36: a host-coherent buffer's bytes as the host writes them, for a submission made after the
    /// write to read; written only while no submission that reads it is outstanding.
    [[nodiscard]] Result mapped (const Buffer& buffer, std::span<std::byte>& bytes) noexcept;
    [[nodiscard]] Result flush (std::chrono::nanoseconds bound) noexcept;
    /// RTM Encode_36: waits at most `bound` for submission `ticket` and those before it, then polls;
    /// `complete` says whether it finished in the bound, which is no failure where it did not. The frame decode's own
    /// thread's wait for its oldest batch, never a worker's.
    [[nodiscard]] Result wait (Ticket ticket, std::chrono::nanoseconds bound, bool& complete) noexcept;

    /// The Vulkan objects lent to the AV1 tile encoder (IrisSlideVulkanVideo.cpp), which drives them on the encode
    /// queue alone and destroys none; the handles as opaque pointers, so this header names no Vulkan type. Null
    /// handles for a device made without encodes_av1.
    struct LentVulkan {
        void*         instance = nullptr;                 ///< VkInstance
        void*         physical_device = nullptr;          ///< VkPhysicalDevice
        void*         device = nullptr;                   ///< VkDevice
        void*         get_instance_proc_addr = nullptr;   ///< PFN_vkGetInstanceProcAddr
        std::uint32_t encode_family = 0;
        void*         encode_queue = nullptr;             ///< VkQueue
    };
    [[nodiscard]] LentVulkan lent () const noexcept;

    /// The name the driver gives the physical device.
    [[nodiscard]] std::string_view name () const noexcept;
    /// The errors the validation layer has reported since the device was made; 0 without validation.
    [[nodiscard]] std::uint64_t validation_errors () const noexcept;

private:
    friend Result create_gpu_device (const GpuDeviceDesc& desc, GpuDevice& device) noexcept;
    std::unique_ptr<State> _state;
};

static_assert(Iris::Htj2k::ComputeDevice<GpuDevice_t>, "the rudimentary device offers every operation a stage and a host use");

} // namespace IrisSlide
#endif /* IrisSlideGpuDevice_hpp */
