// Copyright (c) 2026 Aptix Bio
//
// Tile streams the read tests write into the slides they build (TileRead_12.6, PhantomSlide_20): a
// flat JPEG tile at any level, and an AV1 Z-stack of three flat planes as the encoder codes them.
#ifndef IrisSlideTestTileStreams_hpp
#define IrisSlideTestTileStreams_hpp
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "IrisSlideAv1Tiles.hpp"
#include "IrisSlideCore.hpp"
#include "IrisSlideGeometry.hpp"
#include "IrisSlideJpegFrames.hpp"

namespace tile_streams {
using Stream = std::vector<std::uint8_t>;

/// A JPEG tile @p length pixels square, every pixel @p level in each channel, 4:4:4.
inline Stream flat_jpeg(std::uint32_t length, std::uint8_t level)
{
    const std::vector<std::uint8_t> rgb(std::size_t{length} * length * IrisSlide::RGB_BYTES, level);
    const Iris::Buffer jpeg = IrisSlide::encode_jpeg(rgb, Iris::FORMAT_R8G8B8, IrisSlide::QUALITY_DEFAULT, IrisSlide::SUBSAMPLE_444, length, length);
    const auto* bytes = static_cast<const std::uint8_t*>(jpeg->data());
    return {bytes, bytes + jpeg->size()};
}

/// The focal planes stack_av1 codes, and the step between their levels.
constexpr std::uint16_t STACK = 3;
constexpr std::uint8_t LEVEL_STEP = 60;
/// An AV1 tile RECUT_TILE pixels square of STACK planes, plane p flat at LEVEL_STEP * (p + 1).
inline Stream stack_av1()
{
    std::vector<std::vector<std::uint8_t>> planes;
    for (std::uint16_t p = 0; p < STACK; ++p) planes.emplace_back(IrisSlide::TILE_BYTES, std::uint8_t(LEVEL_STEP * (p + 1)));
    const std::vector<std::span<const std::uint8_t>> spans(planes.begin(), planes.end());
    return IrisSlide::encode_av1_tile(spans, IrisSlide::QUALITY_DEFAULT);
}
} // namespace tile_streams
#endif /* IrisSlideTestTileStreams_hpp */
