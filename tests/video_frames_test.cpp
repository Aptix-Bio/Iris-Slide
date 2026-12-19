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
#include <concepts>
#include <cstdint>
#include <filesystem>
#include <future>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "IrisBuffer.hpp"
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
    IrisSlide::VideoExt::Av1Tiles tiles(count * frame_bytes);
    REQUIRE(tiles.decodes_frames());
    std::promise<std::pair<std::vector<bool>, Iris::Result>> done;
    std::future<std::pair<std::vector<bool>, Iris::Result>> outcome = done.get_future();
    tiles.decode_frames(columns, rows, std::move(frames), [&done](std::vector<bool> decoded, Iris::Result result) {
        done.set_value({std::move(decoded), std::move(result)});
    });
    const auto [decoded, result] = outcome.get();
    INFO(result.message);
    REQUIRE(result.succeeded());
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

namespace {
/// The vulkan tier's stream of a tile, from @p encode, which is handed the completion and submits the tile.
template <class Encode>
    requires std::invocable<Encode&, IrisSlide::VideoExt::Av1TileDone>
std::vector<std::uint8_t> tile_stream (Encode&& encode)
{
    std::promise<std::pair<Iris::Buffer, Iris::Result>> done;
    std::future<std::pair<Iris::Buffer, Iris::Result>> encoded = done.get_future();
    encode([&done](Iris::Buffer stream, Iris::Buffer, Iris::Result result) { done.set_value({std::move(stream), std::move(result)}); });
    auto [stream, result] = encoded.get();
    INFO(result.message);
    REQUIRE(result.succeeded());
    REQUIRE(stream);
    const auto* bytes = static_cast<const std::uint8_t*>(stream->data());
    return {bytes, bytes + stream->size()};
}
} // namespace

// RTM Encode_42 (ZeroCopyTiles_48.13, OpenGpuVulkan_48.8; ARCHITECTURE D49 amended 2026-12-18): a base tile's pixels cross
// PCIe once each way, so the NV12 pass reads a tile the device decoded from the arena's device-local copy, and the host's
// copy is the model's and the pyramid's alone.
TEST_CASE("A tile the device decoded is encoded from the arena's device copy alone", "[.][Encode_42]")
{
    const std::unique_ptr<IrisSlide::Source> source = IrisSlide::open_source(goldens_folder() / SOURCE_SINGLE);
    const std::optional<IrisSlide::Source::FrameGrid> grid = source->frame_grid();
    REQUIRE(grid.has_value());
    const std::uint32_t columns = grid->frame_columns, rows = grid->frame_rows, side = IrisSlide::RECUT_TILE;
    // The tile at the slide's top left, cut from the frames under it (the goldens' are 240 pixels a side, so four), each
    // frame's piece decoded on the device into the arena's first slot, as a base tile's slot holds it; and the same tile
    // cut from the CPU's decode of those frames, the pixels the device's copy must hold.
    const std::uint32_t across = (side + columns - 1) / columns, down = (side + rows - 1) / rows;
    REQUIRE(grid->frames_across >= across);
    REQUIRE(grid->frames_down >= down);
    const std::size_t pitch = std::size_t {side} * RGB_BYTES, tile_bytes = pitch * side;
    std::vector<std::vector<std::uint8_t>> codestreams;
    std::vector<IrisSlide::VideoExt::ArenaFrame> frames;
    std::vector<std::uint8_t> joined, tile(tile_bytes), frame(std::size_t {columns} * rows * RGB_BYTES);
    for (std::uint32_t frame_row = 0; frame_row < down; ++frame_row)
        for (std::uint32_t frame_column = 0; frame_column < across; ++frame_column) {
            const std::span<const std::uint8_t> codestream = source->frame_codestream(frame_column, frame_row, 0, joined);
            REQUIRE_FALSE(codestream.empty());
            codestreams.emplace_back(codestream.begin(), codestream.end());
            const std::uint32_t x = frame_column * columns, y = frame_row * rows;
            const IrisSlide::VideoExt::ArenaPiece piece {.width = std::min(columns, side - x), .height = std::min(rows, side - y),
                                                         .arena_offset = y * pitch + std::size_t {x} * RGB_BYTES, .arena_pitch = pitch};
            REQUIRE(IrisSlide::decode_htj2k_frame(codestreams.back(), IrisSlide::FrameShape {columns, rows}, frame).succeeded());
            for (std::uint32_t line = 0; line < piece.height; ++line)
                std::copy_n(frame.begin() + std::ptrdiff_t(std::size_t {line} * columns * RGB_BYTES), std::size_t {piece.width} * RGB_BYTES,
                            tile.begin() + std::ptrdiff_t(piece.arena_offset + line * pitch));
            frames.push_back({.pieces = {piece}});
        }
    for (std::size_t at = 0; at < frames.size(); ++at) frames[at].codestream = codestreams[at];   // spans taken once the list stops growing
    IrisSlide::VideoExt::Av1Tiles tiles(tile_bytes);
    REQUIRE(tiles.decodes_frames());
    std::promise<std::pair<std::vector<bool>, Iris::Result>> done;
    std::future<std::pair<std::vector<bool>, Iris::Result>> outcome = done.get_future();
    tiles.decode_frames(columns, rows, std::move(frames), [&done](std::vector<bool> decoded, Iris::Result result) {
        done.set_value({std::move(decoded), std::move(result)});
    });
    const auto [decoded, result] = outcome.get();
    INFO(result.message);
    REQUIRE(result.succeeded());
    REQUIRE(decoded == std::vector<bool>(std::size_t {across} * down, true));
    // The decode's host copy is the CPU's tile, then the tile's stream from its own pixels is the one expected.
    const std::span<std::uint8_t> host = tiles.arena();
    REQUIRE(std::equal(tile.begin(), tile.end(), host.begin()));
    constexpr std::uint32_t QINDEX = 48;   // the RTX 5070's step at quality 80 (av1_qindex), any step serving
    const std::vector<std::uint8_t> expected = tile_stream([&tiles, &tile](IrisSlide::VideoExt::Av1TileDone on_encoded) {
        tiles.encode_pixels(tile, Iris::FORMAT_R8G8B8, QINDEX, std::move(on_encoded));
    });
    // The host's copy overwritten after the decode: black, which no stream of the tissue tile matches.
    std::fill(host.begin(), host.begin() + std::ptrdiff_t(tile_bytes), std::uint8_t {0});
    const std::vector<std::uint8_t> from_device = tile_stream([&tiles](IrisSlide::VideoExt::Av1TileDone on_encoded) {
        tiles.encode_arena(0, Iris::FORMAT_R8G8B8, QINDEX, IrisSlide::VideoExt::TileResidence::DEVICE, std::move(on_encoded));
    });
    INFO("the stream from the device copy is " << from_device.size() << " bytes, the CPU-decoded tile's " << expected.size());
    CHECK(from_device == expected);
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
    // RTM Encode_42: every base tile within the slide, its frames all decoded on the device, read from the arena's device
    // copy; the tiles past its edge, whitened by the CPU, from the host's. The golden's frames fill its extent.
    const std::uint32_t inside = grid->frames_across * grid->frame_columns / IrisSlide::RECUT_TILE * (grid->frames_down * grid->frame_rows / IrisSlide::RECUT_TILE);
    CHECK(encoder_test::value_of(lines, "tiles_read_on_device") == std::to_string(inside));
    // No batch fell to the CPU: the log names a reason only where one did.
    CHECK(std::ranges::find(lines, std::string("frame_decode_fallback"), &encoder_test::LogLines::value_type::first) == lines.end());
}
