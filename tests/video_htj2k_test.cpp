// Copyright (c) 2026 Aptix Bio
//
//  video_htj2k_test.cpp
//  RTM Decode_16
//
//  Iris-HTJ2K's GPU stages on the device src/video-ext/ makes, through the adapter the frames' decode records them on
//  (IrisSlideVideoHtj2k.hpp; ByovTestDevice_48.16), each held to its CPU kernel, and the adapter's refusals. The device
//  is made for compute alone, so a machine with no video encoder runs them: the Mac's MoltenVK, a GPU, or a software
//  driver. Hidden from discovery and run by tests/CMakeLists.txt where IRIS_SLIDE_GPU_TESTS asks for the tests that need
//  a Vulkan driver. Moved 2026-12-18 from the tests' own Vulkan device (tests/gpu_test_device.cpp), which the adapter
//  replaces.
//
#include "video-ext/IrisSlideVideoHtj2k.hpp"
#include "IrisHtj2k.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>

using namespace Iris::Htj2k;
using IrisSlide::VideoExt::Htj2kDevice;
using Buffer = Htj2kDevice::Buffer;
using Pipeline = Htj2kDevice::Pipeline;

namespace {
constexpr std::uint32_t RANDOM_SEED = 20261212;

/// A device made for compute alone and the adapter on it, begun for its first submission.
struct OnDevice {
    IrisSlide::VideoExt::Device device {IrisSlide::VideoExt::DeviceUse::COMPUTE};
    Htj2kDevice                 gpu {device.impl(), Htj2kDevice::DISPATCHES_MAX};
    OnDevice () { gpu.begin(); }
};

Buffer made_buffer (Htj2kDevice& gpu, std::uint32_t bytes, Memory memory)
{
    std::optional<Buffer> buffer;
    const Iris::Result made = gpu.create_buffer(BufferDesc {.bytes = bytes, .memory = memory}, buffer);
    INFO(made.message);
    REQUIRE(made.succeeded());
    return std::move(*buffer);
}

/// What was recorded submitted and waited for, and the adapter begun again for the next submission.
void run (Htj2kDevice& gpu)
{
    gpu.submit();
    REQUIRE(gpu.wait(IrisSlide::VideoExt::FENCE_TIMEOUT_NS) == VK_SUCCESS);
    gpu.settle();
    gpu.begin();
}

/// The first @p count values of a host buffer the GPU wrote.
template <class Value>
std::vector<Value> read (const Buffer& buffer, std::size_t count)
{
    buffer.invalidate(0, VK_WHOLE_SIZE);
    std::vector<Value> values(count);
    std::memcpy(values.data(), buffer.mapped(), count * sizeof(Value));
    return values;
}

std::vector<std::byte> bytes_of (std::span<const std::int32_t> values)
{
    std::vector<std::byte> bytes(values.size_bytes());
    std::memcpy(bytes.data(), values.data(), bytes.size());
    return bytes;
}

/// The inverse color stage run on @p gpu over @p y0, @p y1 and @p y2, its pixels read back.
std::vector<std::uint8_t> gpu_inverse_color (Htj2kDevice& gpu, const Pipeline& pipeline, const std::vector<std::int32_t>& y0,
                                             const std::vector<std::int32_t>& y1, const std::vector<std::int32_t>& y2)
{
    const auto pixels = static_cast<std::uint32_t>(y0.size());
    const auto component_bytes = static_cast<std::uint32_t>(pixels * sizeof(std::int32_t));
    const Buffer b0 = made_buffer(gpu, component_bytes, Memory::DEVICE_LOCAL);
    const Buffer b1 = made_buffer(gpu, component_bytes, Memory::DEVICE_LOCAL);
    const Buffer b2 = made_buffer(gpu, component_bytes, Memory::DEVICE_LOCAL);
    const Buffer rgb = made_buffer(gpu, static_cast<std::uint32_t>(inverse_color_rgb_bytes(pixels)), Memory::HOST_COHERENT);
    REQUIRE(gpu.write_buffer(b0, 0, bytes_of(y0)).succeeded());
    REQUIRE(gpu.write_buffer(b1, 0, bytes_of(y1)).succeeded());
    REQUIRE(gpu.write_buffer(b2, 0, bytes_of(y2)).succeeded());
    const Iris::Result recorded = record_inverse_color(gpu, pipeline, ColorBuffers<Htj2kDevice> {b0, b1, b2, rgb, pixels});
    INFO(recorded.message);
    REQUIRE(recorded.succeeded());
    run(gpu);
    return read<std::uint8_t>(rgb, std::size_t {pixels} * Iris::SIMD::channels_of(Iris::SIMD::PixelLayout::RGB));
}
} // namespace

TEST_CASE("A buffer written through the adapter reads back as written", "[.][Decode_16]")
{
    OnDevice on;
    const std::vector<std::int32_t> values {-7, 0, 1, 255, 65536, -2147483647, 42, 3};
    const std::vector<std::byte> written = bytes_of(values);
    const Buffer host = made_buffer(on.gpu, static_cast<std::uint32_t>(written.size()), Memory::HOST_COHERENT);
    REQUIRE(on.gpu.write_buffer(host, 0, written).succeeded());
    run(on.gpu);
    REQUIRE(read<std::int32_t>(host, values.size()) == values);
}

TEST_CASE("The adapter refuses what no stage may ask of it naming the value", "[.][Decode_16]")
{
    OnDevice on;
    const Buffer local = made_buffer(on.gpu, 16, Memory::DEVICE_LOCAL);
    const Iris::Result past = on.gpu.write_buffer(local, 0, std::vector<std::byte>(20));
    REQUIRE(past.failed());
    REQUIRE(past.message.find("20 bytes") != std::string::npos);
    std::optional<Buffer> odd;
    const Iris::Result odd_bytes = on.gpu.create_buffer(BufferDesc {.bytes = 6}, odd);
    REQUIRE(odd_bytes.failed());
    REQUIRE(odd_bytes.message.find("6 bytes") != std::string::npos);
    REQUIRE(!odd.has_value());
    std::optional<Pipeline> wide;
    const Iris::Result too_wide = on.gpu.create_pipeline(PipelineDesc {.buffers = BUFFERS_MAX + 1}, wide);
    REQUIRE(too_wide.failed());
    REQUIRE(too_wide.message.find(std::to_string(BUFFERS_MAX + 1) + " buffers") != std::string::npos);
    std::optional<Pipeline> pipeline;
    REQUIRE(make_inverse_color(on.gpu, pipeline).succeeded());
    const std::array<const Buffer*, 1> one {&local};
    const std::uint32_t pixels = 1;
    const Iris::Result short_of_buffers =
        on.gpu.dispatch(Dispatch<Htj2kDevice> {.pipeline = *pipeline, .push_constants = std::as_bytes(std::span(&pixels, 1)), .buffers = one});
    REQUIRE(short_of_buffers.failed());
    REQUIRE(short_of_buffers.message.find("a dispatch of 1 buffers") != std::string::npos);
    REQUIRE(record_inverse_color(on.gpu, *pipeline, ColorBuffers<Htj2kDevice> {local, local, local, local, 5}).failed());
}

TEST_CASE("The inverse color stage on the GPU equals the CPU kernel byte for byte", "[.][Decode_16]")
{
    OnDevice on;
    std::optional<Pipeline> pipeline;
    REQUIRE(make_inverse_color(on.gpu, pipeline).succeeded());
    std::mt19937 random(RANDOM_SEED);
    std::uniform_int_distribution<int> byte(0, 255);
    for (const std::uint32_t pixels : {1U, 2U, 3U, 4U, 5U, 255U, 256U, 257U, 1023U, 65536U + 3U}) {
        INFO("pixels " << pixels);
        std::vector<std::uint8_t> source(std::size_t {pixels} * Iris::SIMD::channels_of(Iris::SIMD::PixelLayout::RGB));
        for (std::uint8_t& value : source) value = static_cast<std::uint8_t>(byte(random));
        std::vector<std::int32_t> y0(pixels), y1(pixels), y2(pixels);
        REQUIRE(Iris::SIMD::forward_reversible_color(source, Iris::SIMD::PixelLayout::RGB, y0, y1, y2).succeeded());
        std::vector<std::uint8_t> cpu(source.size());
        REQUIRE(Iris::SIMD::inverse_reversible_color(y0, y1, y2, cpu, Iris::SIMD::PixelLayout::RGB).succeeded());
        const std::vector<std::uint8_t> gpu = gpu_inverse_color(on.gpu, *pipeline, y0, y1, y2);
        REQUIRE(gpu == cpu);
        REQUIRE(gpu == source);
    }
}

TEST_CASE("The inverse color stage holds components past 8 bits to 0..255 as the CPU kernel does", "[.][Decode_16]")
{
    // Components no lossless 8-bit codestream carries, whose results fall below 0 and above 255.
    OnDevice on;
    std::optional<Pipeline> pipeline;
    REQUIRE(make_inverse_color(on.gpu, pipeline).succeeded());
    constexpr std::int32_t REACH = 1 << 20;
    constexpr std::uint32_t PIXELS = 4099;
    std::mt19937 random(RANDOM_SEED);
    std::uniform_int_distribution<std::int32_t> wide(-REACH, REACH);
    std::vector<std::int32_t> y0(PIXELS), y1(PIXELS), y2(PIXELS);
    for (std::uint32_t at = 0; at < PIXELS; ++at) {
        y0[at] = wide(random);
        y1[at] = wide(random);
        y2[at] = wide(random);
    }
    std::vector<std::uint8_t> cpu(std::size_t {PIXELS} * Iris::SIMD::channels_of(Iris::SIMD::PixelLayout::RGB));
    REQUIRE(Iris::SIMD::inverse_reversible_color(y0, y1, y2, cpu, Iris::SIMD::PixelLayout::RGB).succeeded());
    REQUIRE(gpu_inverse_color(on.gpu, *pipeline, y0, y1, y2) == cpu);
}

// RTM Decode_16: the HT cleanup stage against the CPU block decoder. The segments are Iris-HTJ2K's decode tests' known
// answers: a 2 x 2 block of one significant sample at bit-plane 2 (so -6), a 64 x 64 block whose MEL events are
// all 0, and a block no packet includes, each written over samples that start as 7 so every write shows.
namespace {
struct CleanupCase {
    std::vector<std::uint8_t> codestream;   // the segments back to back, padded to a word
    std::vector<CleanupBlock> blocks;
    std::uint32_t             samples = 0;
};
CleanupCase cleanup_case ()
{
    CleanupCase made;
    made.codestream = {0x01, 0x62, 0x00, 0xF2, 0x00, 0x00, 0x00, 0x00};
    made.blocks.push_back({.offset = 0, .length = 3, .size = 2 | (2u << 16), .bit_planes = 0 | (3u << 8), .first_sample = 0, .stride = 2});
    made.blocks.push_back({.offset = 3, .length = 2, .size = 64 | (64u << 16), .bit_planes = 9 | (10u << 8), .first_sample = 4, .stride = 64});
    made.blocks.push_back({.offset = 0, .length = 0, .size = 5 | (3u << 16), .bit_planes = 9 | (10u << 8), .first_sample = 4 + 4096, .stride = 5});
    made.samples = 4 + 4096 + 15;
    return made;
}
std::vector<std::byte> raw_bytes (const void* data, std::size_t size)
{
    std::vector<std::byte> bytes((size + 3) / 4 * 4);
    std::memcpy(bytes.data(), data, size);
    return bytes;
}
/// The stage run on @p gpu: the planes and each block's status, read back.
std::pair<std::vector<std::int32_t>, std::vector<std::uint32_t>> gpu_cleanup (Htj2kDevice& gpu, const CleanupCase& test)
{
    std::optional<Pipeline> pipeline;
    REQUIRE(make_ht_cleanup(gpu, pipeline).succeeded());
    std::span<const std::uint32_t> table_words;
    REQUIRE(ht_cleanup_tables(table_words).succeeded());
    const auto count = static_cast<std::uint32_t>(test.blocks.size());
    const Buffer codestream = made_buffer(gpu, static_cast<std::uint32_t>(test.codestream.size()), Memory::DEVICE_LOCAL);
    const Buffer blocks = made_buffer(gpu, count * static_cast<std::uint32_t>(sizeof(CleanupBlock)), Memory::DEVICE_LOCAL);
    const Buffer tables = made_buffer(gpu, static_cast<std::uint32_t>(table_words.size_bytes()), Memory::DEVICE_LOCAL);
    const Buffer planes = made_buffer(gpu, test.samples * static_cast<std::uint32_t>(sizeof(std::int32_t)), Memory::HOST_COHERENT);
    const Buffer status = made_buffer(gpu, count * WORD_BYTES, Memory::HOST_COHERENT);
    REQUIRE(gpu.write_buffer(codestream, 0, raw_bytes(test.codestream.data(), test.codestream.size())).succeeded());
    REQUIRE(gpu.write_buffer(blocks, 0, raw_bytes(test.blocks.data(), test.blocks.size() * sizeof(CleanupBlock))).succeeded());
    REQUIRE(gpu.write_buffer(tables, 0, raw_bytes(table_words.data(), table_words.size_bytes())).succeeded());
    REQUIRE(gpu.write_buffer(planes, 0, bytes_of(std::vector<std::int32_t>(test.samples, 7))).succeeded());
    const Iris::Result recorded = record_ht_cleanup(gpu, *pipeline, CleanupBuffers<Htj2kDevice> {codestream, blocks, tables, planes, status, count});
    INFO(recorded.message);
    REQUIRE(recorded.succeeded());
    run(gpu);
    return {read<std::int32_t>(planes, test.samples), read<std::uint32_t>(status, count)};
}
} // namespace

TEST_CASE("The HT cleanup stage on the GPU gives the CPU block decoder's known samples", "[.][Decode_16]")
{
    OnDevice on;
    const CleanupCase test = cleanup_case();
    // The CPU block decoder's samples for these segments, Iris-HTJ2K's decode tests' known answers: -6 where the 2 x 2
    // block's one significant sample lies, and every other sample 0, the block with no bytes included.
    std::vector<std::int32_t> expected(test.samples, 0);
    expected[0] = -6;
    const auto [samples, statuses] = gpu_cleanup(on.gpu, test);
    CHECK(samples == expected);
    CHECK(statuses == std::vector<std::uint32_t>(test.blocks.size(), static_cast<std::uint32_t>(CleanupStatus::DECODED)));
}

TEST_CASE("The HT cleanup stage reports a block the CPU refuses and why", "[.][Decode_16]")
{
    OnDevice on;
    CleanupCase test = cleanup_case();
    test.codestream = {0x00, 0x0F, 0x01, 0x00};   // Scup 31 in a segment of 3 bytes
    test.blocks.resize(2);
    test.blocks[0].length = 3;
    test.blocks[1] = {.offset = 0, .length = 3, .size = 2 | (2u << 16), .bit_planes = 3 | (3u << 8), .first_sample = 4, .stride = 2};
    test.samples = 8;
    const auto [samples, statuses] = gpu_cleanup(on.gpu, test);
    CHECK(statuses[0] == static_cast<std::uint32_t>(CleanupStatus::SEGMENT));
    CHECK(statuses[1] == static_cast<std::uint32_t>(CleanupStatus::BLOCK));   // 3 missing bit-planes of 3
}

// RTM Decode_16: the inverse wavelet stage against Iris::SIMD::inverse_reversible_53, sample for sample, on planes of
// random samples: odd and even sizes, lone rows and columns, both origin parities, and up to five levels, so every
// half's edge extension, every split and the halving of a lone odd sample run.
TEST_CASE("The inverse wavelet stage on the GPU equals the CPU kernel sample for sample", "[.][Decode_16]")
{
    OnDevice on;
    std::optional<Pipeline> pipeline;
    REQUIRE(make_inverse_53(on.gpu, pipeline).succeeded());
    std::mt19937 random(RANDOM_SEED);
    std::uniform_int_distribution<std::int32_t> values(-4096, 4095);
    struct Shape {
        std::uint32_t width, height, x0, y0, levels;
    };
    for (const Shape shape : {Shape {240, 240, 0, 0, 2}, Shape {61, 37, 0, 0, 5}, Shape {61, 37, 1, 3, 5}, Shape {1, 1, 1, 1, 3},
                              Shape {7, 1, 0, 1, 2}, Shape {1, 9, 1, 0, 2}, Shape {300, 7, 5, 2, 4}, Shape {2, 2, 1, 1, 1}}) {
        CAPTURE(shape.width, shape.height, shape.x0, shape.y0, shape.levels);
        constexpr std::uint32_t planes = 3;
        const std::uint32_t samples = shape.width * shape.height;
        std::vector<std::int32_t> input(std::size_t {samples} * planes);
        for (std::int32_t& value : input) value = values(random);
        std::vector<std::int32_t> expected = input;
        for (std::uint32_t plane = 0; plane < planes; ++plane)
            REQUIRE(Iris::SIMD::inverse_reversible_53({.samples = std::span(expected.data() + std::size_t {plane} * samples, samples),
                                                       .width = shape.width, .height = shape.height, .x0 = shape.x0, .y0 = shape.y0},
                                                      shape.levels).succeeded());
        const auto bytes = static_cast<std::uint32_t>(input.size() * sizeof(std::int32_t));
        const Buffer data = made_buffer(on.gpu, bytes, Memory::HOST_COHERENT);
        const Buffer scratch = made_buffer(on.gpu, bytes, Memory::DEVICE_LOCAL);
        REQUIRE(on.gpu.write_buffer(data, 0, bytes_of(input)).succeeded());
        const Iris::Result recorded = record_inverse_53(on.gpu, *pipeline, WaveletBuffers<Htj2kDevice> {data, scratch, planes, shape.width, shape.height,
                                                                                                        shape.x0, shape.y0, shape.levels});
        INFO(recorded.message);
        REQUIRE(recorded.succeeded());
        run(on.gpu);
        CHECK(read<std::int32_t>(data, input.size()) == expected);
    }
}

// RTM Decode_16: the inverse color stage over a batch of frames whose planes lie in one buffer, against the CPU
// kernel frame by frame; frames of 35 pixels, so an invocation's four pixels straddle two frames.
TEST_CASE("The inverse color stage reads a batch's planes from one buffer as the CPU reads each frame's", "[.][Decode_16]")
{
    OnDevice on;
    std::optional<Pipeline> pipeline;
    REQUIRE(make_inverse_color(on.gpu, pipeline).succeeded());
    constexpr std::uint32_t frames = 5, frame_samples = 35;
    std::mt19937 random(RANDOM_SEED);
    std::uniform_int_distribution<int> channel(0, 255);
    std::vector<std::int32_t> planes(std::size_t {frames} * 3 * frame_samples);
    std::vector<std::uint8_t> expected;
    for (std::uint32_t frame = 0; frame < frames; ++frame) {
        std::vector<std::uint8_t> pixels(frame_samples * 3);
        for (std::uint8_t& value : pixels) value = static_cast<std::uint8_t>(channel(random));
        const auto at = [&planes, frame](std::uint32_t component) {
            return std::span(planes.data() + (std::size_t {frame} * 3 + component) * frame_samples, frame_samples);
        };
        REQUIRE(Iris::SIMD::forward_reversible_color(pixels, Iris::SIMD::PixelLayout::RGB, at(0), at(1), at(2)).succeeded());
        std::vector<std::uint8_t> back(pixels.size());
        REQUIRE(Iris::SIMD::inverse_reversible_color(at(0), at(1), at(2), back, Iris::SIMD::PixelLayout::RGB).succeeded());
        expected.insert(expected.end(), back.begin(), back.end());
    }
    const std::uint32_t pixels = frames * frame_samples;
    const Buffer data = made_buffer(on.gpu, static_cast<std::uint32_t>(planes.size() * sizeof(std::int32_t)), Memory::DEVICE_LOCAL);
    const Buffer rgb = made_buffer(on.gpu, static_cast<std::uint32_t>(inverse_color_rgb_bytes(pixels)), Memory::HOST_COHERENT);
    REQUIRE(on.gpu.write_buffer(data, 0, bytes_of(planes)).succeeded());
    const Iris::Result recorded = record_inverse_color(on.gpu, *pipeline, ColorBuffers<Htj2kDevice> {data, data, data, rgb, pixels, frame_samples,
                                                                                                      3 * frame_samples, frame_samples, 2 * frame_samples});
    INFO(recorded.message);
    REQUIRE(recorded.succeeded());
    run(on.gpu);
    CHECK(read<std::uint8_t>(rgb, expected.size()) == expected);
    // A batch reaching past its buffer is refused before anything is recorded.
    const Buffer small = made_buffer(on.gpu, 64, Memory::DEVICE_LOCAL);
    CHECK(record_inverse_color(on.gpu, *pipeline, ColorBuffers<Htj2kDevice> {small, small, small, rgb, pixels, frame_samples,
                                                                              3 * frame_samples, frame_samples, 2 * frame_samples}).failed());
}
