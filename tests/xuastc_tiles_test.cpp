// RTM Encode_14, Encode_12
// BlockTileEncode_28 (ARCHITECTURE D11, D19, D31): a tile as one bare XUASTC LDR bitstream of its
// full resolution, read back by Basis Universal's transcoder.
#include <cstdint>
#include <span>
#include <stdexcept>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <basisu/transcoder/basisu_transcoder.h>

#include "IrisFileExtension.hpp"
#include "IrisSlideEncoderOptions.hpp"
#include "IrisSlideXuastcTiles.hpp"
#include "encoder_test_support.hpp"
#include "stack_source_support.hpp"

using Catch::Matchers::ContainsSubstring;
using stack_test::in_focus_tile;

namespace {
constexpr std::size_t SIDE = IrisSlide::RECUT_TILE;
constexpr std::size_t RGBA = IrisSlide::RGBA_BYTES;
constexpr std::uint32_t QUALITY = 90;
constexpr double PSNR_FLOOR_DB = 33.0;   // XUASTC LDR 4x4 at quality 90 on a smooth pattern *(to measure)*

/// @p stream transcoded to RGBA8 by Basis Universal's low-level XUASTC transcoder:
/// `transcode_image` on the bare stream, 4x4 blocks, the stream's own
/// header naming its ASTC decode profile, and no deblocking filter, which a bare stream records no
/// choice of and Basis Universal applies only above 4x4.
std::vector<std::uint8_t> transcode(std::span<const std::uint8_t> stream)
{
    basist::basisu_transcoder_init();
    std::vector<std::uint8_t> rgba(SIDE * SIDE * RGBA);
    basist::basisu_lowlevel_xuastc_ldr_transcoder transcoder;
    constexpr std::uint32_t BLOCKS = SIDE / 4, PIXELS = SIDE * SIDE;
    REQUIRE(transcoder.transcode_image(basist::basis_tex_format::cXUASTC_LDR_4x4, true, basist::transcoder_texture_format::cTFRGBA32,
                                       rgba.data(), PIXELS, stream.data(), static_cast<std::uint32_t>(stream.size()), BLOCKS, BLOCKS,
                                       std::uint32_t(SIDE), std::uint32_t(SIDE), 0, 0, static_cast<std::uint32_t>(stream.size()),
                                       basist::cDecodeFlagsNoDeblockFiltering));
    return rgba;
}

double psnr(const std::vector<std::uint8_t>& a, const std::vector<std::uint8_t>& b)
{
    double squared = 0;
    for (std::size_t i = 0; i < SIDE * SIDE; ++i)
        for (std::size_t c = 0; c < 3; ++c) {
            const double d = double(a[i * RGBA + c]) - double(b[i * RGBA + c]);
            squared += d * d;
        }
    return encoder_test::psnr_db(squared, double(SIDE * SIDE * 3));
}
} // namespace

TEST_CASE("An XUASTC tile is one bare XUASTC LDR bitstream its transcoder reads back", "[Encode_14]")
{
    const auto tile = in_focus_tile();
    const auto stream = IrisSlide::encode_xuastc_tile(tile, {.quality = QUALITY});
    REQUIRE_FALSE(stream.empty());
    CHECK(stream.size() < tile.size() / 4);   // supercompressed below UASTC's 1 byte a pixel
    CHECK(psnr(transcode(stream), tile) > PSNR_FLOOR_DB);
}

TEST_CASE("The same tile and options give the same XUASTC stream", "[Encode_12][Encode_14]")
{
    const auto tile = in_focus_tile();
    CHECK(IrisSlide::encode_xuastc_tile(tile, {.quality = QUALITY}) == IrisSlide::encode_xuastc_tile(tile, {.quality = QUALITY}));
}

TEST_CASE("An XUASTC tile is refused for a wrong-sized tile, a quality or an effort it cannot take", "[Encode_14]")
{
    const auto tile = in_focus_tile();
    CHECK_THROWS_WITH(IrisSlide::encode_xuastc_tile(std::span(tile).first(16), {.quality = QUALITY}), ContainsSubstring("16 bytes"));
    CHECK_THROWS_WITH(IrisSlide::encode_xuastc_tile(tile, {.quality = 0}), ContainsSubstring("quality 0"));
    CHECK_THROWS_WITH(IrisSlide::encode_xuastc_tile(tile, {.quality = QUALITY, .effort = IrisSlide::EFFORT_MAX + 1}),
                      ContainsSubstring("effort 7"));
}

TEST_CASE("An XUASTC slide the encoder writes holds level 0 alone, and every tile transcodes", "[Encode_14]")
{
    const encoder_test::ScratchFolder folder;
    IrisSlide::EncoderProgress progress;
    const auto created = stack_test::encode_stack(folder, 1, IrisSlide::TILE_ENCODING_XUASTC, progress);
    INFO(created.message << progress.error);
    REQUIRE(progress.state == IrisSlide::EncoderState::DONE);
    Iris::File::Parser parser;
    REQUIRE(Iris::File::create_parser({.filepath = progress.file}, parser).succeeded());
    const Iris::File::Abstraction::File* file = nullptr;
    REQUIRE(parser.abstraction(file).succeeded());
    CHECK(file->tileTable.encoding == IrisSlide::TILE_ENCODING_XUASTC);
    CHECK(file->tileTable.mipLevels == 1);
    std::size_t tiles = 0;
    for (std::uint32_t layer = 0; layer < file->tileTable.layers.size(); ++layer)
        for (std::uint32_t tile = 0; tile < file->tileTable.layers[layer].size(); ++tile) {
            INFO("layer " << layer << ", tile " << tile);
            std::span<const std::uint8_t> stream;
            REQUIRE(parser.tile(layer, tile, stream).succeeded());
            CHECK(transcode(stream).size() == SIDE * SIDE * RGBA);
            ++tiles;
        }
    CHECK(tiles == 3 * 3 + 2 * 2 + 1);
    std::span<const std::uint8_t> first;
    REQUIRE(parser.tile(std::uint32_t(file->tileTable.layers.size() - 1), 0, first).succeeded());
    stack_test::StackSource source(stack_test::SLIDE, 1);
    std::vector<std::uint8_t> pixels(SIDE * SIDE * RGBA);
    source.read_tile(0, 0, pixels);
    CHECK(psnr(transcode(first), pixels) > PSNR_FLOOR_DB);
}

TEST_CASE("An XUASTC encode takes 4:4:4 when no subsampling is named", "[Encode_09][Encode_14]")
{
    CHECK(IrisSlide::default_subsampling(IrisSlide::TILE_ENCODING_XUASTC) == IrisSlide::SUBSAMPLE_444);
}
