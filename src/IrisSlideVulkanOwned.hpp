//
//  IrisSlideVulkanOwned.hpp
//  RTM Encode_37
//  Iris
//
//  The one owner of a Vulkan object and the one choice of a memory type, shared by the open build's device
//  (IrisSlideGpuDevice.cpp) and its AV1 tile encoder (IrisSlideVulkanVideo.cpp), so the two hold their objects through
//  one template and pick memory by one rule. It includes no Vulkan header: concepts state what each template reads.
//
#pragma once

#include <concepts>
#include <cstdint>
#include <optional>
#include <type_traits>
#include <utility>

namespace IrisSlide {

/// What destroying a Vulkan object needs: a `Context` that destroys a `Handle` by its member `destroy(Handle)`, which
/// throws nothing. `Context` is the device's state or the encoder that made the object, whose dispatch table and device
/// the call reads.
template <class Context, class Handle>
concept VulkanContext = requires (const Context& context, Handle handle) {
    { context.destroy(handle) } noexcept;
};

/// The one owner of a Vulkan object: destroys it through the `Context` that made it when it goes or is reset, so
/// nothing is freed by hand and a step that throws frees what it made. The context is lent: the owner keeps a pointer
/// to it, so the context outlives every owner it lends to, as a struct's members declared before an owner outlive it.
template <class Context, class Handle>
    requires std::is_pointer_v<Handle>   // a Vulkan handle, dispatchable or not, on a 64-bit target
class VulkanOwned {
public:
    VulkanOwned () noexcept = default;
    VulkanOwned (const VulkanOwned&) = delete;
    VulkanOwned& operator= (const VulkanOwned&) = delete;
    VulkanOwned (VulkanOwned&& other) noexcept
        : _context(std::exchange(other._context, nullptr)), _handle(std::exchange(other._handle, Handle{}))
    {}
    VulkanOwned& operator= (VulkanOwned&& other) noexcept
    {
        if (this == &other) return *this;
        reset();
        _context = std::exchange(other._context, nullptr);
        _handle  = std::exchange(other._handle, Handle{});
        return *this;
    }
    ~VulkanOwned () { reset(); }
    [[nodiscard]] Handle get () const noexcept { return _handle; }
    /// Where a vkCreate or vkAllocate call writes the object @p context destroys from now on.
    [[nodiscard]] Handle* out (const Context& context) noexcept
    {
        reset();
        _context = &context;
        return &_handle;
    }
    // The context's requirement is checked here, where its type is complete: an owner may be a member of its own
    // context, declared before the context's destroy is.
    void reset () noexcept
        requires VulkanContext<Context, Handle>
    {
        if (_context != nullptr && _handle != Handle{}) _context->destroy(_handle);
        _context = nullptr;
        _handle  = Handle{};
    }
private:
    const Context* _context = nullptr;
    Handle         _handle{};
};

/// The memory property flags a choice of memory type asks for, named as Vulkan's `VkMemoryPropertyFlagBits` and each
/// equal to Vulkan's bit, which IrisSlideGpuDevice.cpp holds by `static_assert`; a set of them is their bitwise or. A
/// device reports other bits too (protected, lazily allocated), which a type's flags keep and a request never names.
enum class MemoryFlags : std::uint32_t {
    NONE          = 0,
    DEVICE_LOCAL  = 0x1,
    HOST_VISIBLE  = 0x2,
    HOST_COHERENT = 0x4,
    HOST_CACHED   = 0x8,
};
[[nodiscard]] constexpr MemoryFlags operator| (MemoryFlags left, MemoryFlags right) noexcept
{
    return static_cast<MemoryFlags>(static_cast<std::uint32_t>(left) | static_cast<std::uint32_t>(right));
}
[[nodiscard]] constexpr MemoryFlags operator& (MemoryFlags left, MemoryFlags right) noexcept
{
    return static_cast<MemoryFlags>(static_cast<std::uint32_t>(left) & static_cast<std::uint32_t>(right));
}

/// What choosing a memory type reads of Vulkan's `VkPhysicalDeviceMemoryProperties`: its count of types and each type's
/// property flags.
template <class Properties>
concept MemoryProperties = requires (const Properties& types, std::uint32_t type) {
    { types.memoryTypeCount } -> std::convertible_to<std::uint32_t>;
    { types.memoryTypes[type].propertyFlags } -> std::convertible_to<std::uint32_t>;
};

/// The first memory type of `allowed` (a resource's `memoryTypeBits`, one bit a type index) with every flag of
/// `required`, preferring one with every flag of `preferred` too; empty when no allowed type has `required`, which the
/// caller refuses naming both. A preferred flag is a speed-up a device may lack (host-cached memory for a buffer the
/// host reads), so its absence falls back to a type with `required` alone, decided here by the types the device reports.
template <MemoryProperties Properties>
[[nodiscard]] std::optional<std::uint32_t> memory_type_of (const Properties& types, std::uint32_t allowed, MemoryFlags required,
                                                           MemoryFlags preferred) noexcept
{
    std::optional<std::uint32_t> found;
    for (std::uint32_t type = 0; type < types.memoryTypeCount; ++type) {
        const auto flags = static_cast<MemoryFlags>(static_cast<std::uint32_t>(types.memoryTypes[type].propertyFlags));
        if ((allowed & (1U << type)) == 0 || (flags & required) != required) continue;
        if ((flags & preferred) == preferred) return type;
        if (!found.has_value()) found = type;
    }
    return found;
}

} // namespace IrisSlide
