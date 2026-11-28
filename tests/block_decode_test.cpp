// RTM Decode_11
// BlockTileTranscode_5.5 (ARCHITECTURE D11, D19, D32): UASTC and XUASTC tiles read back to 8-bit RGB
// or RGBA, the same pixels Basis Universal's transcoder gives, a stream that is not the layout the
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

TEST_CASE("Every tile of a UASTC or XUASTC slide reads as Basis Universal's transcoder gives it, in every 8-bit layout", "[Decode_11]")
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
    // Each layout is the same pixels, its channels in their order.
    const auto rgba = [&] {
        Iris::Buffer pixels;
        IrisSlide::TileReadInfo info;
        REQUIRE(IrisSlide::read_tile({.slide = slide}, pixels, info).succeeded());
        const auto* p = static_cast<const std::uint8_t*>(pixels->data());
        return std::vector<std::uint8_t>(p, p + info.bytes);
    }();
    for (const auto format : {Iris::FORMAT_R8G8B8, Iris::FORMAT_B8G8R8, Iris::FORMAT_B8G8R8A8}) {
        INFO("format " << int(format));
        Iris::Buffer pixels;
        IrisSlide::TileReadInfo info;
        REQUIRE(IrisSlide::read_tile({.slide = slide, .format = format}, pixels, info).succeeded());
        const std::size_t channels = IrisSlide::bytes_per_pixel(format);
        const bool blue_first = format == Iris::FORMAT_B8G8R8 || format == Iris::FORMAT_B8G8R8A8;
        const auto* p = static_cast<const std::uint8_t*>(pixels->data());
        for (std::size_t i = 0; i < SIDE * SIDE; ++i) {
            REQUIRE(p[i * channels + (blue_first ? 2 : 0)] == rgba[i * RGBA + 0]);
            REQUIRE(p[i * channels + 1] == rgba[i * RGBA + 1]);
            REQUIRE(p[i * channels + (blue_first ? 0 : 2)] == rgba[i * RGBA + 2]);
        }
    }
}

TEST_CASE("A UASTC stream that is not one frame of the declared levels' blocks is refused naming what it holds", "[Decode_11]")
{
    const IrisSlide::Context_t context {IrisSlide::ContextCreateInfo {}};
    const auto decode = [&](const std::vector<std::uint8_t>& stream, std::uint16_t mip_levels) {
        return context.decompress_tile({.compressed = Iris::Wrap_weak_buffer_fom_data(stream.data(), stream.size()),
                                        .desiredFormat = Iris::FORMAT_R8G8B8A8, .encoding = IrisSlide::TILE_ENCODING_UASTC,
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
                                               .desiredFormat = Iris::FORMAT_R8G8B8A8, .encoding = IrisSlide::TILE_ENCODING_XUASTC,
                                               .length = std::uint32_t(SIDE)}),
                      ContainsSubstring("64 bytes"));
}
