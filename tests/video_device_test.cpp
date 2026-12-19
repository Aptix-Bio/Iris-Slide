// Copyright (c) 2026 Aptix Bio
//
//  video_device_test.cpp
//  RTM Encode_41 (VulkanBasePinned_48.9, ARCHITECTURE D49): the open build's Vulkan video device is refused, naming what
//  is missing, where no driver offers AV1 encode, so the encoder can pass to libaom with the reason. The first case is
//  hidden from discovery and run by tests/CMakeLists.txt with the loader pointed at a driver manifest that does not
//  exist; a machine with no Vulkan loader at all, as the CI runners are, is refused for that instead. The second makes
//  two devices at once, as the encoder's threads will: the Vulkan loader is loaded once for the process, so under
//  ThreadSanitizer (the `tsan` preset, whose triplets instrument volk and vk-bootstrap) no write to volk's or
//  vk-bootstrap's process-wide function pointers races another.
//
#include "video-ext/IrisSlideVideoDevice.hpp"
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_exception.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <latch>
#include <string>
#include <thread>

TEST_CASE("With no Vulkan driver the video device is refused naming why", "[.][Encode_41]")
{
    REQUIRE_THROWS_MATCHES(IrisSlide::VideoExt::Device {}, IrisSlide::VideoExt::VideoUnavailable,
                           Catch::Matchers::MessageMatches(
                               Catch::Matchers::Matches("Vulkan video does not start: no Vulkan (loader|driver|device)\\b.*")));
}

TEST_CASE("Two video devices made at once start the same way", "[Encode_41]")
{
    // Each thread makes a device and records "made" or its refusal; the refusal is caught inside the thread, since an
    // exception leaving a thread's entry terminates the process.
    constexpr std::size_t THREADS = 2;
    std::array<std::string, THREADS> outcomes;
    std::latch start {THREADS};
    std::array<std::thread, THREADS> threads;
    for (std::size_t index = 0; index < THREADS; ++index)
        threads[index] = std::thread([&start, &outcome = outcomes[index]] {
            start.arrive_and_wait();
            try {
                const IrisSlide::VideoExt::Device device;
                outcome = "made";
            } catch (const IrisSlide::VideoExt::VideoUnavailable& refusal) {
                outcome = refusal.what();
            }
        });
    for (std::thread& thread : threads) thread.join();   // joined here, as a std::jthread would be; macOS 15's libc++ has none
    CHECK(outcomes[0] == outcomes[1]);
}
