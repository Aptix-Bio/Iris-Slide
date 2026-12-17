// Copyright (c) 2026 Aptix Bio
//
//
//  gpu_test_device.hpp
//  RTM Decode_16
//  Iris
//
//  The tests' Vulkan device, for tests/gpu_device_test.cpp alone: it runs Iris-HTJ2K's GPU stages (it offers the
//  operations of Iris::Htj2k::ComputeDevice) so each is held to its CPU kernel. Iris-Slide's library makes no GPU device
//  (decided 2026-12-16 by the maintainer, ARCHITECTURE D48): an encode's GPU work runs on a parent build's device alone,
//  and this device is the tests' scaffolding, as Iris-HTJ2K's own tests carry theirs.
//
//  Moved 2026-12-13 from Iris-HTJ2K (its src/IrisHtj2kVulkan.cpp, where it was the rudimentary device; Iris-HTJ2K's question
//  of where the device lives, answered 2026-12-13: the consumer supplies it), loaded through Iris-Slide's own entry-point tables instead of
//  volk; moved 2026-12-16 from src/ into tests/.
//
#ifndef IrisSlideGpuTestDevice_hpp
#define IrisSlideGpuTestDevice_hpp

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
    /// The device's Vulkan objects, defined in tests/gpu_test_device.cpp, where Vulkan is included.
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
    [[nodiscard]] Result dispatch (const Dispatch<GpuDevice_t>& dispatch) noexcept;
    [[nodiscard]] Result submit (Ticket& ticket) noexcept;
    [[nodiscard]] bool is_complete (Ticket ticket) noexcept;
    void poll () noexcept;
    [[nodiscard]] Result mapped (const Buffer& buffer, std::span<const std::byte>& bytes) noexcept;
    [[nodiscard]] Result flush (std::chrono::nanoseconds bound) noexcept;

    /// The name the driver gives the physical device.
    [[nodiscard]] std::string_view name () const noexcept;
    /// The errors the validation layer has reported since the device was made; 0 without validation.
    [[nodiscard]] std::uint64_t validation_errors () const noexcept;

private:
    friend Result create_gpu_device (const GpuDeviceDesc& desc, GpuDevice& device) noexcept;
    std::unique_ptr<State> _state;
};

static_assert(Iris::Htj2k::ComputeDevice<GpuDevice_t>, "the tests' device offers every operation a stage and a host use");

} // namespace IrisSlide
#endif /* IrisSlideGpuTestDevice_hpp */
