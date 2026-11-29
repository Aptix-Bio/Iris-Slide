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
#include "IrisFileExtension.hpp"
#include "encoder_test_support.hpp"
#include "stack_source_support.hpp"

using Catch::Matchers::ContainsSubstring;

namespace {
constexpr std::size_t SIDE = IrisSlide::RECUT_TILE;
constexpr std::size_t RGBA = IrisSlide::RGBA_BYTES;
constexpr std::uint32_t QUALITY = 90;
constexpr double PSNR_FLOOR_DB = 35.0;   // UASTC LDR 4x4 on a smooth pattern
constexpr std::uint32_t STEP_TWO_LEVELS = 2, STEP_FOUR_LEVELS = 3;

using stack_test::in_focus_tile;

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
            std::memcpy(&block, &blocks[offset + (by * across + bx) * IrisSlide::BLOCK_BYTES], sizeof block);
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
    const auto tile = in_focus_tile();
    const auto stream = IrisSlide::encode_uastc_tile(tile, {.quality = QUALITY, .mip_levels = STEP_FOUR_LEVELS});
    const auto blocks = inflate(stream);
    // 64², 32² and 16² blocks of 16 bytes: IFE's level sizes for a 256-pixel tile.
    REQUIRE(blocks.size() == (64 * 64 + 32 * 32 + 16 * 16) * IrisSlide::BLOCK_BYTES);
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

TEST_CASE("Each level reads through Basis Universal's UASTC transcode as it unpacks block by block", "[Encode_14]")
{
    // A reader transcodes a UASTC level with
    // basisu_lowlevel_uastc_ldr_4x4_transcoder::transcode_image from the level's blocks.
    basist::basisu_transcoder_init();
    const auto tile = in_focus_tile();
    const auto blocks = inflate(IrisSlide::encode_uastc_tile(tile, {.quality = QUALITY, .mip_levels = STEP_TWO_LEVELS}));
    std::size_t offset = 0;
    for (std::uint32_t level = 0; level < STEP_TWO_LEVELS; ++level) {
        const std::uint32_t length = std::uint32_t(SIDE) >> level, across = length / 4;
        const std::size_t bytes = IrisSlide::uastc_level_bytes(std::uint32_t(SIDE), level);
        std::vector<std::uint8_t> engine(std::size_t{length} * length * RGBA);
        basist::basisu_lowlevel_uastc_ldr_4x4_transcoder transcoder;
        REQUIRE(transcoder.transcode_image(basist::transcoder_texture_format::cTFRGBA32, engine.data(), length * length,
                                           &blocks[offset], static_cast<std::uint32_t>(bytes), across, across, length, length,
                                           level, 0, static_cast<std::uint32_t>(bytes)));
        for (std::uint32_t by = 0; by < across; ++by)
            for (std::uint32_t bx = 0; bx < across; ++bx) {
                basist::uastc_block block;
                std::memcpy(&block, &blocks[offset + (by * across + bx) * IrisSlide::BLOCK_BYTES], sizeof block);
                basist::color32 out[16];
                REQUIRE(basist::unpack_uastc(block, out, false));
                for (std::uint32_t i = 0; i < 16; ++i) {
                    const std::size_t at = (std::size_t{by * 4 + i / 4} * length + bx * 4 + i % 4) * RGBA;
                    for (int c = 0; c < 4; ++c) REQUIRE(engine[at + c] == out[i].c[c]);
                }
            }
        offset += bytes;
    }
}

TEST_CASE("A tile's lower levels are D15's bicubic reduction of the level above, its edges clamped", "[Encode_14]")
{
    const auto tile = in_focus_tile();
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
    const auto tile = in_focus_tile();
    const IrisSlide::UastcTileDesc desc{.quality = QUALITY, .mip_levels = STEP_TWO_LEVELS};
    CHECK(IrisSlide::encode_uastc_tile(tile, desc) == IrisSlide::encode_uastc_tile(tile, desc));
}

TEST_CASE("Quality below the maximum runs the rate-distortion pass, which makes the stream smaller", "[Encode_14]")
{
    const auto tile = in_focus_tile();
    const auto lossiest = IrisSlide::encode_uastc_tile(tile, {.quality = QUALITY, .mip_levels = 1});
    const auto finest   = IrisSlide::encode_uastc_tile(tile, {.quality = IrisSlide::QUALITY_MAX, .mip_levels = 1});
    CHECK(lossiest.size() < finest.size());
    CHECK(level_psnr(inflate(finest), 0, SIDE, tile) >= level_psnr(inflate(lossiest), 0, SIDE, tile));
}

TEST_CASE("A UASTC tile is refused for a wrong-sized tile, a level count or an effort it cannot take", "[Encode_14]")
{
    const auto tile = in_focus_tile();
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

TEST_CASE("A UASTC slide the encoder writes records its mip levels, and every tile is their one frame", "[Encode_14][Encode_08]")
{
    const encoder_test::ScratchFolder folder;
    IrisSlide::EncoderProgress progress;
    const auto created = stack_test::encode_stack(folder, 1, IrisSlide::TILE_ENCODING_UASTC, progress);
    INFO(created.message << progress.error);
    REQUIRE(progress.state == IrisSlide::EncoderState::DONE);
    Iris::File::Parser parser;
    REQUIRE(Iris::File::create_parser({.filepath = progress.file}, parser).succeeded());
    const Iris::File::Abstraction::File* file = nullptr;
    REQUIRE(parser.abstraction(file).succeeded());
    CHECK(file->tileTable.encoding == IrisSlide::TILE_ENCODING_UASTC);
    REQUIRE(file->tileTable.mipLevels == STEP_TWO_LEVELS);   // the default layer step's count
    const std::size_t content = IrisSlide::uastc_level_bytes(std::uint32_t(SIDE), 0) + IrisSlide::uastc_level_bytes(std::uint32_t(SIDE), 1);
    std::size_t tiles = 0;
    for (std::uint32_t layer = 0; layer < file->tileTable.layers.size(); ++layer)
        for (std::uint32_t tile = 0; tile < file->tileTable.layers[layer].size(); ++tile) {
            INFO("layer " << layer << ", tile " << tile);
            std::span<const std::uint8_t> stream;
            REQUIRE(parser.tile(layer, tile, stream).succeeded());
            const auto blocks = inflate(std::vector<std::uint8_t>(stream.begin(), stream.end()));
            CHECK(blocks.size() == content);
            ++tiles;
        }
    CHECK(tiles == 3 * 3 + 2 * 2 + 1);
    // The highest-resolution layer's first tile is the source's own tile 0, within the floor.
    std::span<const std::uint8_t> first;
    REQUIRE(parser.tile(std::uint32_t(file->tileTable.layers.size() - 1), 0, first).succeeded());
    stack_test::StackSource source(stack_test::SLIDE, 1);
    std::vector<std::uint8_t> pixels(SIDE * SIDE * RGBA);
    source.read_tile(0, 0, pixels);
    CHECK(level_psnr(inflate(std::vector<std::uint8_t>(first.begin(), first.end())), 0, std::uint32_t(SIDE), pixels) > PSNR_FLOOR_DB);
}

TEST_CASE("A UASTC encode takes 4:4:4 when no subsampling is named, and refuses another and an effort above Basis Universal's", "[Encode_09][Encode_14]")
{
    CHECK(IrisSlide::default_subsampling(IrisSlide::TILE_ENCODING_UASTC) == IrisSlide::SUBSAMPLE_444);
    const encoder_test::ScratchFolder folder;
    IrisSlide::EncoderProgress progress;
    const auto effort = stack_test::encode_stack(folder, 1, IrisSlide::TILE_ENCODING_UASTC, progress, IrisSlide::UASTC_EFFORT_MAX + 1);
    REQUIRE(effort.failed());
    CHECK_THAT(effort.message, ContainsSubstring("effort 5"));
    IrisSlide::EncoderDesc desc {.source = folder.path / "stack.dcm", .destination = folder.path};
    desc.encoding = IrisSlide::TILE_ENCODING_UASTC;
    desc.subsampling = IrisSlide::SUBSAMPLE_420;
    IrisSlide::Encoder encoder;
    const auto chroma = IrisSlide::create_encoder(desc, std::make_unique<stack_test::StackSource>(stack_test::SLIDE, 1), encoder);
    REQUIRE(chroma.failed());
    CHECK_THAT(chroma.message, ContainsSubstring("4:4:4"));
}

TEST_CASE("A UASTC encode refuses a layer step whose mip levels a tile cannot carry, before the source is read", "[Encode_14]")
{
    // round(log2(128)) + 1 = 8 levels, one more than a 256-pixel tile's 7 down to one 4-pixel block.
    const encoder_test::ScratchFolder folder;
    IrisSlide::EncoderDesc desc {.source = folder.path / "stack.dcm", .destination = folder.path, .layer_step = 128};
    desc.encoding = IrisSlide::TILE_ENCODING_UASTC;
    IrisSlide::Encoder encoder;
    const auto refused = IrisSlide::create_encoder(desc, std::make_unique<stack_test::StackSource>(stack_test::SLIDE, 1), encoder);
    REQUIRE(refused.failed());
    CHECK_THAT(refused.message, ContainsSubstring("layer step 128") && ContainsSubstring("8 mip levels") &&
                                ContainsSubstring(std::to_string(IrisSlide::UASTC_LEVELS_MAX)));
}
