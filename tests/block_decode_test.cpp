// RTM Decode_11
// BlockTileTranscode_5.5 (ARCHITECTURE D11, D19, D32): UASTC and XUASTC tiles read back to 8-bit RGB
// or RGBA, or as ASTC 4x4 or BC7 blocks, the same pixels Basis Universal's transcoder gives, a stream that is not the layout the
// tile table declares refused naming what it holds.
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <zstd.h>
#include <basisu/transcoder/basisu_transcoder.h>

#include "IrisFileExtension.hpp"
#include "IrisSlideCore.hpp"
#include "IrisSlidePriv.hpp"
#include "IrisSlideTiles.hpp"
#include "IrisSlideUastcTiles.hpp"
#include "IrisSlideXuastcTiles.hpp"
#include "encoder_test_support.hpp"
#include "stack_source_support.hpp"

using Catch::Matchers::ContainsSubstring;

namespace {
constexpr std::size_t SIDE = IrisSlide::RECUT_TILE;
constexpr std::size_t RGBA = IrisSlide::RGBA_BYTES;

/// The RGBA8 pixels Basis Universal's own transcoder gives for a tile's stream: a UASTC tile's
/// level 0 or an XUASTC tile, through Basis Universal's low-level calls.
std::vector<std::uint8_t> basis_rgba(IrisSlide::Encoding encoding, std::span<const std::uint8_t> stream)
{
    basist::basisu_transcoder_init();
    constexpr std::uint32_t BLOCKS = SIDE / 4, PIXELS = SIDE * SIDE;
    std::vector<std::uint8_t> rgba(SIDE * SIDE * RGBA);
    if (encoding == IrisSlide::TILE_ENCODING_UASTC) {
        std::vector<std::uint8_t> blocks(ZSTD_getFrameContentSize(stream.data(), stream.size()));
        REQUIRE(ZSTD_decompress(blocks.data(), blocks.size(), stream.data(), stream.size()) == blocks.size());
        const auto level0 = static_cast<std::uint32_t>(IrisSlide::uastc_level_bytes(std::uint32_t(SIDE), 0));
        basist::basisu_lowlevel_uastc_ldr_4x4_transcoder transcoder;
        REQUIRE(transcoder.transcode_image(basist::transcoder_texture_format::cTFRGBA32, rgba.data(), PIXELS, blocks.data(), level0,
                                           BLOCKS, BLOCKS, std::uint32_t(SIDE), std::uint32_t(SIDE), 0, 0, level0));
    } else {
        basist::basisu_lowlevel_xuastc_ldr_transcoder transcoder;
        REQUIRE(transcoder.transcode_image(basist::basis_tex_format::cXUASTC_LDR_4x4, true, basist::transcoder_texture_format::cTFRGBA32,
                                           rgba.data(), PIXELS, stream.data(), static_cast<std::uint32_t>(stream.size()), BLOCKS, BLOCKS,
                                           std::uint32_t(SIDE), std::uint32_t(SIDE), 0, 0, static_cast<std::uint32_t>(stream.size()),
                                           basist::cDecodeFlagsNoDeblockFiltering));
    }
    return rgba;
}
} // namespace

TEST_CASE("Every tile of a UASTC or XUASTC slide reads as Basis Universal's transcoder gives it, in both 8-bit layouts", "[Decode_11]")
{
    const auto encoding = GENERATE(IrisSlide::TILE_ENCODING_UASTC, IrisSlide::TILE_ENCODING_XUASTC);
    INFO("encoding " << int(encoding));
    const encoder_test::ScratchFolder folder;
    IrisSlide::EncoderProgress progress;
    const auto created = stack_test::encode_stack(folder, 1, encoding, progress);
    INFO(created.message << progress.error);
    REQUIRE(progress.state == IrisSlide::EncoderState::DONE);
    const IrisSlide::Slide slide = IrisSlide::open_slide({.filePath = progress.file.string()});
    REQUIRE(slide);
    Iris::File::Parser parser;
    REQUIRE(Iris::File::create_parser({.filepath = progress.file}, parser).succeeded());
    const Iris::File::Abstraction::File* file = nullptr;
    REQUIRE(parser.abstraction(file).succeeded());
    for (std::uint32_t layer = 0; layer < file->tileTable.layers.size(); ++layer)
        for (std::uint32_t tile = 0; tile < file->tileTable.layers[layer].size(); ++tile) {
            INFO("layer " << layer << ", tile " << tile);
            std::span<const std::uint8_t> stream;
            REQUIRE(parser.tile(layer, tile, stream).succeeded());
            const auto expected = basis_rgba(encoding, stream);
            Iris::Buffer pixels;
            IrisSlide::TileReadInfo info;
            const auto read = IrisSlide::read_tile({.slide = slide, .layer = layer, .tile = tile}, pixels, info);
            INFO(read.message);
            REQUIRE(read.succeeded());
            REQUIRE(info.bytes == expected.size());
            CHECK(std::memcmp(pixels->data(), expected.data(), expected.size()) == 0);
        }
    // RGB8 is the same pixels without alpha.
    const auto rgba = [&] {
        Iris::Buffer pixels;
        IrisSlide::TileReadInfo info;
        REQUIRE(IrisSlide::read_tile({.slide = slide}, pixels, info).succeeded());
        const auto* p = static_cast<const std::uint8_t*>(pixels->data());
        return std::vector<std::uint8_t>(p, p + info.bytes);
    }();
    Iris::Buffer pixels;
    IrisSlide::TileReadInfo info;
    REQUIRE(IrisSlide::read_tile({.slide = slide, .layout = IrisSlide::TileLayout::RGB8}, pixels, info).succeeded());
    const auto* p = static_cast<const std::uint8_t*>(pixels->data());
    for (std::size_t i = 0; i < SIDE * SIDE; ++i)
        for (std::size_t c = 0; c < IrisSlide::RGB_BYTES; ++c) REQUIRE(p[i * IrisSlide::RGB_BYTES + c] == rgba[i * RGBA + c]);
}

TEST_CASE("A UASTC stream that is not one frame of the declared levels' blocks is refused naming what it holds", "[Decode_11]")
{
    const IrisSlide::Context_t context {IrisSlide::ContextCreateInfo {}};
    const auto decode = [&](const std::vector<std::uint8_t>& stream, std::uint16_t mip_levels) {
        return context.decompress_tile({.compressed = Iris::Wrap_weak_buffer_fom_data(stream.data(), stream.size()),
                                        .layout = IrisSlide::TileLayout::RGBA8, .encoding = IrisSlide::TILE_ENCODING_UASTC,
                                        .length = std::uint32_t(SIDE), .mip_levels = mip_levels});
    };
    const auto frame_of = [](std::size_t bytes) {
        const std::vector<std::uint8_t> content(bytes, 0);
        std::vector<std::uint8_t> frame(ZSTD_compressBound(bytes));
        frame.resize(ZSTD_compress(frame.data(), frame.size(), content.data(), content.size(), 1));
        return frame;
    };
    const std::size_t one_level = IrisSlide::uastc_level_bytes(std::uint32_t(SIDE), 0);
    // A frame of one level where the table declares two: both sizes named.
    CHECK_THROWS_WITH(decode(frame_of(one_level), 2),
                      ContainsSubstring(std::to_string(one_level)) &&
                      ContainsSubstring(std::to_string(one_level + IrisSlide::uastc_level_bytes(std::uint32_t(SIDE), 1))));
    // A second frame after the first: the bytes past the frame named.
    auto twice = frame_of(one_level);
    const auto first = twice.size();
    twice.insert(twice.end(), twice.begin(), twice.end());
    CHECK_THROWS_WITH(decode(twice, 1), ContainsSubstring(std::to_string(first)) && ContainsSubstring(std::to_string(twice.size())));
    // Not a Zstandard frame at all.
    CHECK_THROWS_WITH(decode(std::vector<std::uint8_t>(64, 0x11), 1), ContainsSubstring("Zstandard"));
}

TEST_CASE("An XUASTC stream Basis Universal cannot read is refused naming its size", "[Decode_11]")
{
    const IrisSlide::Context_t context {IrisSlide::ContextCreateInfo {}};
    const std::vector<std::uint8_t> junk(64, 0x11);
    CHECK_THROWS_WITH(context.decompress_tile({.compressed = Iris::Wrap_weak_buffer_fom_data(junk.data(), junk.size()),
                                               .layout = IrisSlide::TileLayout::RGBA8, .encoding = IrisSlide::TILE_ENCODING_XUASTC,
                                               .length = std::uint32_t(SIDE)}),
                      ContainsSubstring("64 bytes"));
}

TEST_CASE("A UASTC or XUASTC tile reads as ASTC 4x4 or BC7 blocks, as Basis Universal transcodes it", "[Decode_11]")
{
    const auto encoding = GENERATE(IrisSlide::TILE_ENCODING_UASTC, IrisSlide::TILE_ENCODING_XUASTC);
    const auto layout = GENERATE(IrisSlide::TileLayout::ASTC_4X4, IrisSlide::TileLayout::BC7);
    INFO("encoding " << int(encoding) << ", layout " << int(layout));
    const encoder_test::ScratchFolder folder;
    IrisSlide::EncoderProgress progress;
    stack_test::encode_stack(folder, 1, encoding, progress);
    REQUIRE(progress.state == IrisSlide::EncoderState::DONE);
    const IrisSlide::Slide slide = IrisSlide::open_slide({.filePath = progress.file.string()});
    REQUIRE(slide);
    Iris::File::Parser parser;
    REQUIRE(Iris::File::create_parser({.filepath = progress.file}, parser).succeeded());
    std::span<const std::uint8_t> stream;
    REQUIRE(parser.tile(0, 0, stream).succeeded());
    constexpr std::uint32_t BLOCKS = SIDE / 4;
    constexpr std::size_t BLOCK_BYTES = std::size_t{BLOCKS} * BLOCKS * 16;
    const auto target = layout == IrisSlide::TileLayout::ASTC_4X4 ? basist::transcoder_texture_format::cTFASTC_LDR_4x4_RGBA
                                                        : basist::transcoder_texture_format::cTFBC7_RGBA;
    std::vector<std::uint8_t> expected(BLOCK_BYTES);
    basist::basisu_transcoder_init();
    if (encoding == IrisSlide::TILE_ENCODING_UASTC) {
        std::vector<std::uint8_t> blocks(ZSTD_getFrameContentSize(stream.data(), stream.size()));
        REQUIRE(ZSTD_decompress(blocks.data(), blocks.size(), stream.data(), stream.size()) == blocks.size());
        const auto level0 = static_cast<std::uint32_t>(IrisSlide::uastc_level_bytes(std::uint32_t(SIDE), 0));
        basist::basisu_lowlevel_uastc_ldr_4x4_transcoder transcoder;
        REQUIRE(transcoder.transcode_image(target, expected.data(), BLOCKS * BLOCKS, blocks.data(), level0, BLOCKS, BLOCKS,
                                           std::uint32_t(SIDE), std::uint32_t(SIDE), 0, 0, level0));
    } else {
        basist::basisu_lowlevel_xuastc_ldr_transcoder transcoder;
        REQUIRE(transcoder.transcode_image(basist::basis_tex_format::cXUASTC_LDR_4x4, true, target, expected.data(), BLOCKS * BLOCKS,
                                           stream.data(), static_cast<std::uint32_t>(stream.size()), BLOCKS, BLOCKS,
                                           std::uint32_t(SIDE), std::uint32_t(SIDE), 0, 0, static_cast<std::uint32_t>(stream.size()),
                                           basist::cDecodeFlagsNoDeblockFiltering));
    }
    Iris::Buffer pixels;
    IrisSlide::TileReadInfo info;
    const auto read = IrisSlide::read_tile({.slide = slide, .layout = layout}, pixels, info);
    INFO(read.message);
    REQUIRE(read.succeeded());
    CHECK(info.layout == layout);
    REQUIRE(info.bytes == BLOCK_BYTES);
    CHECK(std::memcmp(pixels->data(), expected.data(), BLOCK_BYTES) == 0);
}

TEST_CASE("A JPEG or AV1 tile asked for a GPU block layout is refused naming the layout and the encoding", "[Decode_11]")
{
    const auto encoding = GENERATE(IrisSlide::TILE_ENCODING_JPEG, IrisSlide::TILE_ENCODING_AV1);
    const encoder_test::ScratchFolder folder;
    IrisSlide::EncoderProgress progress;
    stack_test::encode_stack(folder, 1, encoding, progress);
    REQUIRE(progress.state == IrisSlide::EncoderState::DONE);
    const IrisSlide::Slide slide = IrisSlide::open_slide({.filePath = progress.file.string()});
    REQUIRE(slide);
    IrisSlide::TileReadInfo info;
    const auto refused = IrisSlide::get_tile_read_info({.slide = slide, .layout = IrisSlide::TileLayout::BC7}, info);
    REQUIRE(refused.failed());
    CHECK_THAT(refused.message, ContainsSubstring("layout BC7") &&
                                ContainsSubstring("encoding " + std::to_string(int(encoding))));
}

TEST_CASE("A UASTC tile declaring more mip levels than its tile length's blocks is refused before any level is sized", "[Decode_11]")
{
    // A 256-pixel tile has 7 levels down to one 4-pixel block; MIP_LEVELS is 16-bit, so a count that
    // would shift a 32-bit length by 32 or more is refused before the levels are sized.
    const IrisSlide::Context_t context {IrisSlide::ContextCreateInfo {}};
    const std::vector<std::uint8_t> stream(64, 0x11);
    for (const std::uint16_t levels : {std::uint16_t{8}, std::uint16_t{40}, std::uint16_t{65535}}) {
        INFO("mip levels " << levels);
        CHECK_THROWS_WITH(context.decompress_tile({.compressed = Iris::Wrap_weak_buffer_fom_data(stream.data(), stream.size()),
                                                   .layout = IrisSlide::TileLayout::RGBA8, .encoding = IrisSlide::TILE_ENCODING_UASTC,
                                                   .length = std::uint32_t(SIDE), .mip_levels = levels}),
                          ContainsSubstring(std::to_string(levels) + " mip levels"));
    }
}

TEST_CASE("An XUASTC stream whose header records another size than the tile length is refused naming both", "[Decode_11]")
{
    const auto stream = IrisSlide::encode_xuastc_tile(stack_test::in_focus_tile(), {.quality = 90});
    const IrisSlide::Context_t context {IrisSlide::ContextCreateInfo {}};
    constexpr std::uint32_t DECLARED = SIDE / 2;
    CHECK_THROWS_WITH(context.decompress_tile({.compressed = Iris::Wrap_weak_buffer_fom_data(stream.data(), stream.size()),
                                               .layout = IrisSlide::TileLayout::RGBA8, .encoding = IrisSlide::TILE_ENCODING_XUASTC,
                                               .length = DECLARED}),
                      ContainsSubstring(std::to_string(SIDE) + " x " + std::to_string(SIDE)) &&
                      ContainsSubstring("tile length is " + std::to_string(DECLARED)));
}
