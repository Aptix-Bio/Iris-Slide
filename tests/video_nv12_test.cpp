// Copyright (c) 2026 Aptix Bio
//
//  video_nv12_test.cpp
//  RTM Encode_42 (ZeroCopyTiles_48.13, ARCHITECTURE D49): the GPU's RGB to NV12 conversion, which the Vulkan video tier
//  records ahead of each tile's encode, gives the CPU tier's 4:2:0 (tile_to_i420) byte for byte,
//  for a tile read in place at a word offset of a larger buffer, as the tile arena's base tiles are, in RGB and in RGBA.
//  Both are the same integer arithmetic, so equality is required. It runs on a device made for compute alone, so it
//  needs no video encoder: the Mac's MoltenVK, a GPU, or a software driver. Hidden from discovery and run by
//  tests/CMakeLists.txt where IRIS_SLIDE_GPU_TESTS asks for the tests that need a Vulkan driver.
//
#include "video-ext/IrisSlideVideoNv12.hpp"
#include "IrisSlideAv1Tiles.hpp"
#include "IrisSlideGeometry.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <random>
#include <ranges>
#include <vector>

#include <catch2/catch_test_macros.hpp>

namespace {
using namespace IrisSlide::VideoExt;
constexpr std::uint32_t LENGTH = IrisSlide::RECUT_TILE;
constexpr std::size_t PIXELS = std::size_t {LENGTH} * LENGTH;
constexpr std::uint32_t SOURCE_WORD = 17;   // the tile's first word in its buffer: not at the start, as an arena slot's

/// A tile of smooth gradients under noise, so every 2 x 2 block's average and every coefficient is exercised, with one
/// block of pure red and one of pure blue.
std::vector<std::uint8_t> tile_pixels (std::uint8_t bytes_per_pixel)
{
    std::mt19937 random(20261217);
    std::uniform_int_distribution<int> noise(-24, 24);
    std::vector<std::uint8_t> pixels(PIXELS * bytes_per_pixel);
    for (std::size_t p = 0; p < PIXELS; ++p) {
        const auto x = int(p % LENGTH), y = int(p / LENGTH);
        const std::array<int, 3> rgb {x + noise(random), y + noise(random), (x + y) / 2 + noise(random)};
        for (std::size_t c = 0; c < bytes_per_pixel; ++c)
            pixels[p * bytes_per_pixel + c] = std::uint8_t(std::clamp(c < 3 ? rgb[c] : 255, 0, 255));
    }
    // The first 2 x 2 block pure red and the next pure blue: red's V and blue's U round to 256, which is held to 255.
    for (const std::size_t row : {std::size_t {0}, std::size_t {1}})
        for (std::size_t x = 0; x < 4; ++x)
            for (std::size_t c = 0; c < 3; ++c)
                pixels[(row * LENGTH + x) * bytes_per_pixel + c] = c == (x < 2 ? 0 : 2) ? 255 : 0;
    return pixels;
}

/// The CPU tier's NV12: tile_to_i420's planes, U and V interleaved.
std::vector<std::uint8_t> cpu_nv12 (const std::vector<std::uint8_t>& pixels, Iris::Format format)
{
    const std::vector<std::uint8_t> i420 = IrisSlide::tile_to_i420(pixels, format);
    std::vector<std::uint8_t> nv12(i420.begin(), i420.begin() + std::ptrdiff_t(PIXELS));
    const std::size_t chroma = PIXELS / 4;
    for (std::size_t i = 0; i < chroma; ++i) {
        nv12.push_back(i420[PIXELS + i]);
        nv12.push_back(i420[PIXELS + chroma + i]);
    }
    return nv12;
}

/// The GPU's NV12 of @p pixels on @p device, the tile read at SOURCE_WORD of its buffer.
std::vector<std::uint8_t> gpu_nv12 (const Device& device, const std::vector<std::uint8_t>& pixels, Iris::Format format)
{
    const Device::Impl& vk = device.impl();
    const Nv12Pass pass(vk);
    const Buffer source(vk._allocator.get(), SOURCE_WORD * WORD_BYTES + pixels.size(), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, Memory::HOST_WRITTEN);
    std::memcpy(source.mapped() + SOURCE_WORD * WORD_BYTES, pixels.data(), pixels.size());
    source.flush(0, VK_WHOLE_SIZE);
    const Buffer nv12(vk._allocator.get(), nv12_bytes(LENGTH), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, Memory::HOST_RANDOM);
    Submission submission(vk, 1, Nv12Pass::BUFFERS);
    submission.begin();
    pass.record(submission.command(), submission.set(pass.set_layout()), source.get(), SOURCE_WORD * WORD_BYTES, format, nv12.get(), LENGTH);
    submission.submit();
    check(submission.wait(FENCE_TIMEOUT_NS), "vkWaitForFences");
    nv12.invalidate(0, VK_WHOLE_SIZE);
    return {nv12.mapped(), nv12.mapped() + nv12_bytes(LENGTH)};
}
} // namespace

TEST_CASE("The GPU's NV12 of a tile read in place is the CPU's 4:2:0", "[.][Encode_42]")
{
    const Device device(DeviceUse::COMPUTE);
    for (const Iris::Format format : {Iris::FORMAT_R8G8B8, Iris::FORMAT_R8G8B8A8}) {
        INFO("format " << int(format));
        const std::vector<std::uint8_t> pixels = tile_pixels(std::uint8_t(IrisSlide::bytes_per_pixel(format)));
        const std::vector<std::uint8_t> gpu = gpu_nv12(device, pixels, format), cpu = cpu_nv12(pixels, format);
        REQUIRE(gpu.size() == cpu.size());
        const auto equal = std::size_t(std::ranges::count_if(std::views::iota(std::size_t {0}, gpu.size()),
                                                             [&gpu, &cpu](std::size_t i) { return gpu[i] == cpu[i]; }));
        INFO(equal << " of " << gpu.size() << " bytes equal");
        CHECK(equal == gpu.size());
    }
}
