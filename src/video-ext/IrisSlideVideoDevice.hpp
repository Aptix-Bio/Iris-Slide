// Copyright (c) 2026 Aptix Bio
//
//  IrisSlideVideoDevice.hpp
//  RTM Build_13, Encode_41
//
//  The open build's one Vulkan device, for Vulkan video's AV1 encode (ARCHITECTURE D49): vk-bootstrap makes it, volk loads
//  the Vulkan loader at run time, and its one queue is a family that encodes AV1. Its interface names no Vulkan type, so
//  src/video-ext/IrisSlideVideoDevice.cpp alone includes vk-bootstrap's and volk's headers (Build_10).
//
#ifndef IrisSlideVideoDevice_hpp
#define IrisSlideVideoDevice_hpp
#include <memory>
#include <stdexcept>

namespace IrisSlide::VideoExt {
/// Vulkan video's AV1 encode does not start on this machine; the message names what is missing. Its own type, so the
/// encoder passes to libaom on this refusal alone, and any other failure stays a failure.
class VideoUnavailable : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};
class Device {
public:
    /// The first device, in vk-bootstrap's order, that offers Vulkan video's AV1 encode. Throws VideoUnavailable
    /// beginning "Vulkan video does not start: " and naming what is missing (the Vulkan loader, a driver, a device with
    /// the AV1 encode extensions and feature, or a queue family that encodes AV1), so the encoder passes to libaom. The
    /// Vulkan loader is loaded once for the process, so a process that found none refuses every later device until it
    /// restarts.
    Device ();
    ~Device ();
    Device (const Device&) = delete;
    Device& operator= (const Device&) = delete;
private:
    struct Impl;
    std::unique_ptr<Impl> _impl;
};
} // namespace IrisSlide::VideoExt
#endif /* IrisSlideVideoDevice_hpp */
