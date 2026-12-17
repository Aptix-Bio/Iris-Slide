// Copyright (c) 2026 Aptix Bio
//
//  video_nv12_test.cpp
//  RTM Encode_42 (ZeroCopyTiles_48.13, ARCHITECTURE D49): the GPU's RGB to NV12 conversion, which the Vulkan video tier
//  records ahead of each tile's encode, gives the CPU tier's 4:2:0 (libyuv's J420, through tile_to_i420) byte for byte,
//  for a tile read in place at a word offset of a larger buffer, as the tile arena's base tiles are, in RGB and in RGBA.
//  Measured equal in every byte on MoltenVK (macOS arm64, libyuv's NEON rows) and on the RTX 5070 (Windows x64, libyuv's
//  x86 rows), 2026-12-17, so equality is required. It runs on a device made for compute alone, so it needs no video encoder: the Mac's MoltenVK, a GPU, or
//  a software driver. Hidden from discovery and run by tests/CMakeLists.txt where IRIS_SLIDE_GPU_TESTS asks for the
//  tests that need a Vulkan driver.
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
constexpr std::uint32_t WORD_BYTES = 4;
constexpr std::uint64_t FENCE_TIMEOUT_NS = 10'000'000'000ULL;

/// A tile of smooth gradients under noise, so every 2 x 2 block's average and every coefficient is exercised.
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
    return pixels;
}

/// The CPU tier's NV12: tile_to_i420's planes, U and V interleaved.
std::vector<std::uint8_t> cpu_nv12 (const std::vector<std::uint8_t>& pixels, PixelLayout layout)
{
    const std::vector<std::uint8_t> i420 =
        IrisSlide::tile_to_i420(pixels, layout == PixelLayout::RGB ? IrisSlide::TileLayout::RGB : IrisSlide::TileLayout::RGBA);
    std::vector<std::uint8_t> nv12(i420.begin(), i420.begin() + std::ptrdiff_t(PIXELS));
    const std::size_t chroma = PIXELS / 4;
    for (std::size_t i = 0; i < chroma; ++i) {
        nv12.push_back(i420[PIXELS + i]);
        nv12.push_back(i420[PIXELS + chroma + i]);
    }
    return nv12;
}

/// The GPU's NV12 of @p pixels on @p device, the tile read at SOURCE_WORD of its buffer.
std::vector<std::uint8_t> gpu_nv12 (const Device& device, const std::vector<std::uint8_t>& pixels, PixelLayout layout)
{
    const Device::Impl& vk = device.impl();
    const vkb::DispatchTable& table = vk._table;
    const Nv12Pass pass(vk);
    const Buffer source(vk._allocator.get(), SOURCE_WORD * WORD_BYTES + pixels.size(), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, Memory::HOST_WRITTEN);
    std::memcpy(source.mapped() + SOURCE_WORD * WORD_BYTES, pixels.data(), pixels.size());
    source.flush(0, VK_WHOLE_SIZE);
    const Buffer nv12(vk._allocator.get(), nv12_bytes(LENGTH), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, Memory::HOST_RANDOM);
    const VkCommandPoolCreateInfo pool_info {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = vk._compute.family};
    VkCommandPool pool_handle = VK_NULL_HANDLE;
    check(table.createCommandPool(&pool_info, nullptr, &pool_handle), "vkCreateCommandPool");
    const OwnedCommandPool pool(table, pool_handle);
    const VkDescriptorPoolSize sizes {.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = Nv12Pass::BUFFERS};
    const VkDescriptorPoolCreateInfo descriptors {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1,
                                                  .poolSizeCount = 1, .pPoolSizes = &sizes};
    VkDescriptorPool descriptor_handle = VK_NULL_HANDLE;
    check(table.createDescriptorPool(&descriptors, nullptr, &descriptor_handle), "vkCreateDescriptorPool");
    const OwnedDescriptorPool descriptor_pool(table, descriptor_handle);
    const VkDescriptorSetLayout set_layout = pass.set_layout();
    const VkDescriptorSetAllocateInfo set_info {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = descriptor_handle,
                                                .descriptorSetCount = 1, .pSetLayouts = &set_layout};
    VkDescriptorSet set = VK_NULL_HANDLE;
    check(table.allocateDescriptorSets(&set_info, &set), "vkAllocateDescriptorSets");
    const VkCommandBufferAllocateInfo command_info {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool_handle,
                                                    .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    VkCommandBuffer command = VK_NULL_HANDLE;
    check(table.allocateCommandBuffers(&command_info, &command), "vkAllocateCommandBuffers");
    const VkCommandBufferBeginInfo begin {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                          .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    check(table.beginCommandBuffer(command, &begin), "vkBeginCommandBuffer");
    pass.record(command, set, source.get(), SOURCE_WORD * WORD_BYTES, layout, nv12.get(), LENGTH);
    // The shader's writes made visible to the host's read after the fence.
    const VkMemoryBarrier2 to_host {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                                    .srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, .dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT,
                                    .dstAccessMask = VK_ACCESS_2_HOST_READ_BIT};
    const VkDependencyInfo dependency {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &to_host};
    table.cmdPipelineBarrier2(command, &dependency);
    check(table.endCommandBuffer(command), "vkEndCommandBuffer");
    const VkFenceCreateInfo fence_info {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence_handle = VK_NULL_HANDLE;
    check(table.createFence(&fence_info, nullptr, &fence_handle), "vkCreateFence");
    const OwnedFence fence(table, fence_handle);
    const VkCommandBufferSubmitInfo submitted {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = command};
    const VkSubmitInfo2 submit {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .commandBufferInfoCount = 1, .pCommandBufferInfos = &submitted};
    check(table.queueSubmit2(vk._compute.queue, 1, &submit, fence_handle), "vkQueueSubmit2");
    check(table.waitForFences(1, &fence_handle, VK_TRUE, FENCE_TIMEOUT_NS), "vkWaitForFences");
    nv12.invalidate(0, VK_WHOLE_SIZE);
    return {nv12.mapped(), nv12.mapped() + nv12_bytes(LENGTH)};
}
} // namespace

TEST_CASE("The GPU's NV12 of a tile read in place is the CPU's 4:2:0", "[.][Encode_42]")
{
    const Device device(DeviceUse::COMPUTE);
    for (const PixelLayout layout : {PixelLayout::RGB, PixelLayout::RGBA}) {
        INFO("bytes a pixel " << int(layout));
        const std::vector<std::uint8_t> pixels = tile_pixels(std::uint8_t(layout));
        const std::vector<std::uint8_t> gpu = gpu_nv12(device, pixels, layout), cpu = cpu_nv12(pixels, layout);
        REQUIRE(gpu.size() == cpu.size());
        const auto equal = std::size_t(std::ranges::count_if(std::views::iota(std::size_t {0}, gpu.size()),
                                                             [&gpu, &cpu](std::size_t i) { return gpu[i] == cpu[i]; }));
        INFO(equal << " of " << gpu.size() << " bytes equal");
        CHECK(equal == gpu.size());
    }
}
