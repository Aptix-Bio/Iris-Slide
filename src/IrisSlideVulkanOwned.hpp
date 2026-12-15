//
//  IrisSlideVulkanOwned.hpp
//  RTM Encode_37
//  Iris
//
//  The one owner of a Vulkan object, shared by the open build's device (IrisSlideGpuDevice.cpp) and its AV1 tile
//  encoder (IrisSlideVulkanVideo.cpp), so the two hold their objects through one template.
//
#pragma once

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

} // namespace IrisSlide
