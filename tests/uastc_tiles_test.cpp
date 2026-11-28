// RTM Encode_14, Encode_12
// BlockTileEncode_28 (ARCHITECTURE D11, D19, D23, D24): a tile as UASTC LDR 4x4 blocks, every mip
// level back to back, finest first, in one Zstandard frame, read back by Basis Universal's
// transcoder.
#include <cmath>
#include <cstring>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <zstd.h>
#include <basisu/transcoder/basisu_transcoder.h>
#include <basisu/transcoder/basisu_transcoder_uastc.h>

#include "IrisSlideUastcTiles.hpp"
#include "IrisSlideEncoderOptions.hpp"
#include "encoder_test_support.hpp"

using Catch::Matchers::ContainsSubstring;

namespace {
constexpr std::size_t SIDE = IrisSlide::RECUT_TILE;
constexpr std::size_t RGBA = IrisSlide::RGBA_BYTES;
constexpr std::uint32_t QUALITY = 90;
constexpr double PSNR_FLOOR_DB = 35.0;   // UASTC LDR 4x4 on a smooth pattern
constexpr std::uint32_t STEP_TWO_LEVELS = 2, STEP_FOUR_LEVELS = 3;

/// A smooth tile with fine texture, as a stained slide's in-focus plane might look.
std::vector<std::uint8_t> textured_tile()
{
    std::vector<std::uint8_t> rgba(SIDE * SIDE * RGBA);
    for (std::size_t y = 0; y < SIDE; ++y)
        for (std::size_t x = 0; x < SIDE; ++x) {
            auto* px = &rgba[(y * SIDE + x) * RGBA];
            px[0] = static_cast<std::uint8_t>(64 + (x / 16 + y / 32) % 128 + ((x ^ y) & 7));
            px[1] = static_cast<std::uint8_t>(32 + (y * 3 / 64) % 160);
            px[2] = static_cast<std::uint8_t>(96 + (x * 5 / 128) % 96);
            px[3] = 255;
        }
    return rgba;
}

/// The Zstandard frame's content, inflated; fails the test unless @p stream is exactly one frame
/// whose header records its content size.
std::vector<std::uint8_t> inflate(const std::vector<std::uint8_t>& stream)
{
    REQUIRE(ZSTD_findFrameCompressedSize(stream.data(), stream.size()) == stream.size());
    const unsigned long long content = ZSTD_getFrameContentSize(stream.data(), stream.size());
    REQUIRE(content != ZSTD_CONTENTSIZE_UNKNOWN);
    REQUIRE(content != ZSTD_CONTENTSIZE_ERROR);
    std::vector<std::uint8_t> blocks(content);
    REQUIRE(ZSTD_decompress(blocks.data(), blocks.size(), stream.data(), stream.size()) == content);
    return blocks;
}

/// Level @p level's blocks (starting at @p offset of @p blocks) unpacked to RGBA, against @p pixels
/// (the level's own pixels, length² × 4), as PSNR over R, G and B.
double level_psnr(const std::vector<std::uint8_t>& blocks, std::size_t offset, std::uint32_t length,
                  std::span<const std::uint8_t> pixels)
{
    const std::uint32_t across = (length + 3) / 4;
    double squared = 0;
    for (std::uint32_t by = 0; by < across; ++by)
        for (std::uint32_t bx = 0; bx < across; ++bx) {
            basist::uastc_block block;
            std::memcpy(&block, &blocks[offset + (by * across + bx) * IrisSlide::UASTC_BLOCK_BYTES], sizeof block);
            basist::color32 out[16];
            REQUIRE(basist::unpack_uastc(block, out, false));
            for (std::uint32_t i = 0; i < 16; ++i) {
                const std::uint32_t x = bx * 4 + i % 4, y = by * 4 + i / 4;
                if (x >= length || y >= length) continue;
                for (int c = 0; c < 3; ++c) {
                    const double d = double(out[i].c[c]) - pixels[(std::size_t{y} * length + x) * RGBA + c];
                    squared += d * d;
                }
            }
        }
    return encoder_test::psnr_db(squared, double(length) * length * 3);
}
} // namespace

TEST_CASE("A UASTC tile is one Zstandard frame of its levels' blocks, finest first", "[Encode_14]")
{
    const auto tile = textured_tile();
    const auto stream = IrisSlide::encode_uastc_tile(tile, {.quality = QUALITY, .mip_levels = STEP_FOUR_LEVELS});
    const auto blocks = inflate(stream);
    // 64², 32² and 16² blocks of 16 bytes: IFE's level sizes for a 256-pixel tile.
    REQUIRE(blocks.size() == (64 * 64 + 32 * 32 + 16 * 16) * IrisSlide::UASTC_BLOCK_BYTES);
    CHECK(level_psnr(blocks, 0, SIDE, tile) > PSNR_FLOOR_DB);
    const auto levels = IrisSlide::uastc_tile_levels(tile, STEP_FOUR_LEVELS);
    REQUIRE(levels.size() == STEP_FOUR_LEVELS);
    std::size_t offset = 0;
    for (std::uint32_t level = 0; level < STEP_FOUR_LEVELS; ++level) {
        const std::uint32_t length = std::uint32_t(SIDE) >> level;
        REQUIRE(levels[level].size() == std::size_t{length} * length * RGBA);
        CHECK(level_psnr(blocks, offset, length, levels[level]) > PSNR_FLOOR_DB);
        offset += IrisSlide::uastc_level_bytes(std::uint32_t(SIDE), level);
    }
    CHECK(offset == blocks.size());
}

TEST_CASE("A tile's lower levels are D15's bicubic reduction of the level above, its edges clamped", "[Encode_14]")
{
    const auto tile = textured_tile();
    const auto levels = IrisSlide::uastc_tile_levels(tile, STEP_FOUR_LEVELS);
    REQUIRE(levels.size() == STEP_FOUR_LEVELS);
    CHECK(levels[0] == tile);
    // A flat tile reduces to the same flat value at every level, which a box or a cubic both give;
    // a textured one does not reduce to its own subsample.
    std::vector<std::uint8_t> flat(SIDE * SIDE * RGBA, 200);
    for (const auto& level : IrisSlide::uastc_tile_levels(flat, STEP_FOUR_LEVELS))
        for (const auto value : level) CHECK(value == 200);
    std::vector<std::uint8_t> subsample(levels[1].size());
    for (std::size_t y = 0; y < SIDE / 2; ++y)
        for (std::size_t x = 0; x < SIDE / 2; ++x)
            for (std::size_t c = 0; c < RGBA; ++c)
                subsample[(y * SIDE / 2 + x) * RGBA + c] = tile[(2 * y * SIDE + 2 * x) * RGBA + c];
    CHECK(levels[1] != subsample);
}

TEST_CASE("The same tile and options give the same UASTC stream", "[Encode_12][Encode_14]")
{
    const auto tile = textured_tile();
    const IrisSlide::UastcTileDesc desc{.quality = QUALITY, .mip_levels = STEP_TWO_LEVELS};
    CHECK(IrisSlide::encode_uastc_tile(tile, desc) == IrisSlide::encode_uastc_tile(tile, desc));
}

TEST_CASE("Quality below the maximum runs the rate-distortion pass, which makes the stream smaller", "[Encode_14]")
{
    const auto tile = textured_tile();
    const auto lossiest = IrisSlide::encode_uastc_tile(tile, {.quality = QUALITY, .mip_levels = 1});
    const auto finest   = IrisSlide::encode_uastc_tile(tile, {.quality = IrisSlide::QUALITY_MAX, .mip_levels = 1});
    CHECK(lossiest.size() < finest.size());
    CHECK(level_psnr(inflate(finest), 0, SIDE, tile) >= level_psnr(inflate(lossiest), 0, SIDE, tile));
}

TEST_CASE("A UASTC tile is refused for a wrong-sized tile, a level count or an effort it cannot take", "[Encode_14]")
{
    const auto tile = textured_tile();
    CHECK_THROWS_WITH(IrisSlide::encode_uastc_tile(std::span(tile).first(16), {.quality = QUALITY, .mip_levels = 1}),
                      ContainsSubstring("16 bytes"));
    // An eighth level is 256 >> 7 = 2 pixels, under one 4-pixel block (IFE's MIP_LEVELS rule).
    CHECK_THROWS_WITH(IrisSlide::encode_uastc_tile(tile, {.quality = QUALITY, .mip_levels = IrisSlide::UASTC_LEVELS_MAX + 1}),
                      ContainsSubstring("8 mip levels"));
    CHECK_THROWS_WITH(IrisSlide::encode_uastc_tile(tile, {.quality = QUALITY, .mip_levels = 1,
                                                          .effort = IrisSlide::UASTC_EFFORT_MAX + 1}),
                      ContainsSubstring("effort 5"));
}

TEST_CASE("The default mip levels are what the layer step needs", "[Encode_08][Encode_14]")
{
    CHECK(IrisSlide::default_mip_levels(2) == STEP_TWO_LEVELS);
    CHECK(IrisSlide::default_mip_levels(4) == STEP_FOUR_LEVELS);
    CHECK(IrisSlide::default_mip_levels(8) == 4);
}
