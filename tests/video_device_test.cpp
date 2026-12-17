// Copyright (c) 2026 Aptix Bio
//
//  video_device_test.cpp
//  RTM Encode_41 (VulkanBasePinned_48.9, ARCHITECTURE D49): the open build's Vulkan video device is refused, naming what
//  is missing, where no driver offers AV1 encode, so the encoder can pass to libaom with the reason. The case is hidden
//  from discovery and run by tests/CMakeLists.txt with the loader pointed at a driver manifest that does not exist; a
//  machine with no Vulkan loader at all, as the CI runners are, is refused for that instead.
//
#include "video-ext/IrisSlideVideoDevice.hpp"
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_exception.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

TEST_CASE("With no Vulkan driver the video device is refused naming why", "[.][Encode_41]")
{
    REQUIRE_THROWS_MATCHES(IrisSlide::VideoExt::Device {}, IrisSlide::VideoExt::VideoUnavailable,
                           Catch::Matchers::MessageMatches(
                               Catch::Matchers::Matches("Vulkan video does not start: no Vulkan (loader|driver|device)\\b.*")));
}
