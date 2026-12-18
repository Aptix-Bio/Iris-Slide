// Copyright (c) 2026 Aptix Bio
//
//  video_frames_test.cpp
//  RTM Decode_17 (OpenGpuVulkan_48.8, ARCHITECTURE D49): HTJ2K source frames decoded on the vulkan tier's device, through
//  Iris-HTJ2K's GPU stages, are the CPU's decode byte for byte, each written where its pieces name in the tile arena; and
//  an encode on that tier decodes its HTJ2K frames there, its log naming how many. Both need a driver that encodes AV1, the
//  tier's device, so they are hidden from discovery and run by name (label gpu-encode, GpuEncodeTestsPlaced_48.12) with
//  the decode goldens' fixture, whose one-plane source is HTJ2K (D27).
//
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <future>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "IrisSlideEncoder.hpp"
#include "IrisSlideFrameCodec.hpp"
#include "IrisSlideSource.hpp"
#include "video-ext/IrisSlideVideoAv1Tiles.hpp"
#include "encoder_log.hpp"
#include "encoder_test_support.hpp"

namespace {
constexpr std::size_t RGB_BYTES = 3;
/// The decode goldens' one-plane source: an 8 x 8-tile window of lossless HTJ2K frames (D27).
constexpr const char* SOURCE_SINGLE = "src/grid_8x8/grid_8x8.dcm";
std::filesystem::path goldens_folder()
{
    return IRIS_SLIDE_GOLDENS;
}
} // namespace

TEST_CASE("Every golden source frame decoded on the vulkan tier's device is the CPU's decode byte for byte", "[.][Decode_17]")
{
    const std::unique_ptr<IrisSlide::Source> source = IrisSlide::open_source(goldens_folder() / SOURCE_SINGLE);
    const std::optional<IrisSlide::Source::FrameGrid> grid = source->frame_grid();
    REQUIRE(grid.has_value());
    const std::uint32_t columns = grid->frame_columns, rows = grid->frame_rows;
    const std::size_t frame_bytes = std::size_t {columns} * rows * RGB_BYTES, count = std::size_t {grid->frames_across} * grid->frames_down;
    // Each frame whole, one piece, at its own place in an arena of every frame.
    std::vector<std::vector<std::uint8_t>> codestreams;
    std::vector<std::uint8_t> joined;
    for (std::uint32_t row = 0; row < grid->frames_down; ++row)
        for (std::uint32_t column = 0; column < grid->frames_across; ++column) {
            const std::span<const std::uint8_t> codestream = source->frame_codestream(column, row, 0, joined);
            REQUIRE_FALSE(codestream.empty());
            codestreams.emplace_back(codestream.begin(), codestream.end());
        }
    std::vector<IrisSlide::VideoExt::ArenaFrame> frames(count);
    for (std::size_t at = 0; at < count; ++at)
        frames[at] = {.codestream = codestreams[at],
                      .pieces = {{.width = columns, .height = rows, .arena_offset = at * frame_bytes, .arena_pitch = std::size_t {columns} * RGB_BYTES}}};
    IrisSlide::VideoExt::Av1Tiles tiles(IrisSlide::RECUT_TILE, count * frame_bytes);
    REQUIRE(tiles.decodes_frames());
    std::promise<std::pair<std::vector<bool>, std::string>> done;
    std::future<std::pair<std::vector<bool>, std::string>> outcome = done.get_future();
    tiles.decode_frames(columns, rows, std::move(frames), [&done](std::vector<bool> decoded, std::string error) {
        done.set_value({std::move(decoded), std::move(error)});
    });
    const auto [decoded, error] = outcome.get();
    INFO(error);
    REQUIRE(error.empty());
    REQUIRE(decoded.size() == count);
    // Each frame the device decoded against Iris-HTJ2K's CPU decode of the same codestream.
    const std::span<const std::uint8_t> arena = tiles.arena();
    std::vector<std::uint8_t> cpu(frame_bytes);
    std::size_t on_device = 0, differing = 0, first_differing = count;
    for (std::size_t at = 0; at < count; ++at) {
        if (!decoded[at]) continue;
        ++on_device;
        REQUIRE(IrisSlide::decode_htj2k_frame(codestreams[at], IrisSlide::FrameShape {columns, rows}, cpu).succeeded());
        if (std::equal(cpu.begin(), cpu.end(), arena.begin() + std::ptrdiff_t(at * frame_bytes))) continue;
        ++differing;
        first_differing = std::min(first_differing, at);
    }
    INFO(count << " frames, " << on_device << " decoded on the device, " << differing << " differing from the CPU's, the first at " << first_differing);
    CHECK(on_device == count);
    CHECK(differing == 0);
}

TEST_CASE("An encode of HTJ2K frames on the vulkan tier decodes them on its device and its log names how many", "[.][Decode_17]")
{
    const std::filesystem::path path = goldens_folder() / SOURCE_SINGLE;
    std::unique_ptr<IrisSlide::Source> source = IrisSlide::open_source(path);
    const std::optional<IrisSlide::Source::FrameGrid> grid = source->frame_grid();
    REQUIRE(grid.has_value());
    const std::size_t count = std::size_t {grid->frames_across} * grid->frames_down;
    encoder_test::ScratchFolder folder;
    const IrisSlide::EncoderDesc desc {.source = path, .destination = folder.path, .encoding = IrisSlide::TILE_ENCODING_AV1, .quality = 80,
                                       .subsampling = IrisSlide::SUBSAMPLE_420, .concurrency = 4, .tier = IrisSlide::EncodeTier::VULKAN};
    IrisSlide::Encoder encoder;
    const Iris::Result created = IrisSlide::create_encoder(desc, {.model = IrisSlide::EncoderModel::MODEL_NONE}, std::move(source), encoder);
    INFO(created.message);
    REQUIRE(created.succeeded());
    REQUIRE(IrisSlide::dispatch_encoder(encoder).succeeded());
    const IrisSlide::EncoderProgress progress = encoder_test::wait_for(encoder);
    INFO(progress.error);
    REQUIRE(progress.state == IrisSlide::EncoderState::DONE);
    const encoder_test::LogLines lines = encoder_test::read_log(folder.path / "grid_8x8.av1.log");
    CHECK(encoder_test::value_of(lines, "tier") == "vulkan");
    CHECK(encoder_test::value_of(lines, "frames_on_device") == std::to_string(count));
    // No batch fell to the CPU: the log names a reason only where one did.
    CHECK(std::ranges::find(lines, std::string("frame_decode_fallback"), &encoder_test::LogLines::value_type::first) == lines.end());
}
