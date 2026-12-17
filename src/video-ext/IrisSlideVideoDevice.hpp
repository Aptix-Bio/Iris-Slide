// Copyright (c) 2026 Aptix Bio
//
//  IrisSlideVideoDevice.hpp
//  RTM Build_13, Encode_41
//
//  The open build's one Vulkan device, for Vulkan video's AV1 encode (ARCHITECTURE D49): vk-bootstrap makes it, volk loads
//  the Vulkan loader at run time, and VMA allocates its memory. It has a queue of a family that runs compute and, made for
//  AV1 encode, a queue of a family that encodes AV1, the same queue where one family does both. Its interface names no
//  Vulkan type, so only src/video-ext/'s files include vk-bootstrap's, volk's and VMA's headers (Build_10), through
//  IrisSlideVideoDevicePriv.hpp.
//
#ifndef IrisSlideVideoDevice_hpp
#define IrisSlideVideoDevice_hpp
#include <cstdint>
#include <memory>
#include <stdexcept>

namespace IrisSlide::VideoExt {
/// Vulkan video's AV1 encode does not start on this machine; the message names what is missing. Its own type, so the
/// encoder passes to libaom on this refusal alone, and any other failure stays a failure.
class VideoUnavailable : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};
/// What a device is made for: Vulkan video's AV1 encode, with a compute queue beside it for the tile's 4:2:0 conversion;
/// or compute alone (Iris-HTJ2K's decode stages and the conversion, on a machine with no AV1 encode, as tests run them).
enum class DeviceUse : std::uint8_t { AV1_ENCODE, COMPUTE };
class Device {
public:
    /// The first device, in vk-bootstrap's order, that offers @p use on Vulkan 1.3. Throws VideoUnavailable beginning
    /// "Vulkan video does not start: " (for COMPUTE, "Vulkan compute does not start: ") and naming what is missing (the
    /// Vulkan loader, a driver, a device with the AV1 encode extensions and feature, a queue family that encodes AV1, or
    /// one that runs compute), so the encoder passes to libaom. The Vulkan loader is loaded once for the process, so a
    /// process that found none refuses every later device until it restarts.
    explicit Device (DeviceUse use = DeviceUse::AV1_ENCODE);
    ~Device ();
    Device (const Device&) = delete;
    Device& operator= (const Device&) = delete;
    struct Impl;
    /// The device's Vulkan objects, for src/video-ext/'s own files (IrisSlideVideoDevicePriv.hpp).
    Impl& impl () const noexcept { return *_impl; }
private:
    std::unique_ptr<Impl> _impl;
};
} // namespace IrisSlide::VideoExt
#endif /* IrisSlideVideoDevice_hpp */
