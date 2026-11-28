//
//  IrisSlideBlockDecode.cpp
//  Iris
//
// RTM Decode_11
#include "IrisSlideBlockDecode.hpp"

#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include <zstd.h>
#include <basisu/transcoder/basisu_transcoder.h>

#include "IrisSlideGeometry.hpp"

namespace IrisSlide {
namespace {
/// Basis Universal's transcoder tables, built once per process before the first tile is read.
void initialise_transcoder()
{
    static std::once_flag once;
    std::call_once(once, [] { basist::basisu_transcoder_init(); });
}

/// @p rgba (length² RGBA8) into @p pixels in @p format's layout; checks @p pixels' size first.
void write_pixels(const std::vector<std::uint8_t>& rgba, std::uint32_t length, Iris::Format format, std::span<std::uint8_t> pixels)
{
    const PixelLayout layout = pixel_layout(format);
    const std::size_t count = std::size_t{length} * length;
    if (pixels.size() != count * layout.channels)
        throw std::runtime_error("a block-compressed tile of " + std::to_string(length) + " pixels takes " +
                                 std::to_string(count * layout.channels) + " bytes; " + std::to_string(pixels.size()) + " were given");
    for (std::size_t i = 0; i < count; ++i) {
        std::uint8_t* out = &pixels[i * layout.channels];
        out[layout.red]   = rgba[i * RGBA_BYTES + 0];
        out[layout.green] = rgba[i * RGBA_BYTES + 1];
        out[layout.blue]  = rgba[i * RGBA_BYTES + 2];
        if (layout.channels == RGBA_BYTES) out[3] = rgba[i * RGBA_BYTES + 3];
    }
}
} // namespace

void decode_uastc_tile (std::span<const std::uint8_t> stream, std::uint32_t length, std::uint32_t mip_levels,
                        Iris::Format format, std::span<std::uint8_t> pixels)
{
    const std::uint32_t levels = mip_levels ? mip_levels : 1;   // IFE: 0 and 1 mean level 0 alone
    if (length == 0 || (length >> (levels - 1)) < UASTC_BLOCK_EDGE)
        throw std::runtime_error("UASTC tile: " + std::to_string(levels) + " mip levels of a " + std::to_string(length) +
                                 "-pixel tile leave a level under one 4-pixel block");
    std::size_t expected = 0;
    for (std::uint32_t level = 0; level < levels; ++level) expected += uastc_level_bytes(length, level);
    // One frame and nothing after it, its declared content the levels' blocks, before anything is inflated.
    const std::size_t frame = ZSTD_findFrameCompressedSize(stream.data(), stream.size());
    if (ZSTD_isError(frame))
        throw std::runtime_error("UASTC tile: its " + std::to_string(stream.size()) + " bytes are not a Zstandard frame (" +
                                 ZSTD_getErrorName(frame) + ")");
    if (frame != stream.size())
        throw std::runtime_error("UASTC tile: its Zstandard frame ends at byte " + std::to_string(frame) + " of " +
                                 std::to_string(stream.size()) + "; a tile is one frame");
    const unsigned long long declared = ZSTD_getFrameContentSize(stream.data(), stream.size());
    if (declared != expected)
        throw std::runtime_error("UASTC tile: its Zstandard frame holds " +
                                 (declared == ZSTD_CONTENTSIZE_UNKNOWN || declared == ZSTD_CONTENTSIZE_ERROR ? std::string("no recorded size")
                                                                                                              : std::to_string(declared) + " bytes") +
                                 " where " + std::to_string(levels) + " levels of a " + std::to_string(length) + "-pixel tile are " +
                                 std::to_string(expected));
    std::vector<std::uint8_t> blocks(expected);
    const std::size_t inflated = ZSTD_decompress(blocks.data(), blocks.size(), stream.data(), stream.size());
    if (ZSTD_isError(inflated) || inflated != expected)
        throw std::runtime_error("UASTC tile: Zstandard inflated " +
                                 (ZSTD_isError(inflated) ? std::string(ZSTD_getErrorName(inflated)) : std::to_string(inflated) + " bytes") +
                                 " of the " + std::to_string(expected) + " its frame records");
    initialise_transcoder();
    const std::uint32_t across = (length + UASTC_BLOCK_EDGE - 1) / UASTC_BLOCK_EDGE;
    const auto level0 = static_cast<std::uint32_t>(uastc_level_bytes(length, 0));
    std::vector<std::uint8_t> rgba(std::size_t{length} * length * RGBA_BYTES);
    basist::basisu_lowlevel_uastc_ldr_4x4_transcoder transcoder;
    if (!transcoder.transcode_image(basist::transcoder_texture_format::cTFRGBA32, rgba.data(), length * length, blocks.data(), level0,
                                    across, across, length, length, 0, 0, level0))
        throw std::runtime_error("UASTC tile: Basis Universal refused level 0's " + std::to_string(level0) + " bytes of blocks");
    write_pixels(rgba, length, format, pixels);
}

void decode_xuastc_tile (std::span<const std::uint8_t> stream, std::uint32_t length, Iris::Format format,
                         std::span<std::uint8_t> pixels)
{
    initialise_transcoder();
    const std::uint32_t across = (length + UASTC_BLOCK_EDGE - 1) / UASTC_BLOCK_EDGE;
    std::vector<std::uint8_t> rgba(std::size_t{length} * length * RGBA_BYTES);
    basist::basisu_lowlevel_xuastc_ldr_transcoder transcoder;
    // The stream's header names its decode profile; a bare stream records no deblocking choice, and
    // Basis Universal applies one only above 4x4 (`BASISU_DEBLOCKING_BLOCK_SIZE_THRESHOLD`, 80 texels).
    if (!transcoder.transcode_image(basist::basis_tex_format::cXUASTC_LDR_4x4, true, basist::transcoder_texture_format::cTFRGBA32,
                                    rgba.data(), length * length, stream.data(), static_cast<std::uint32_t>(stream.size()), across, across,
                                    length, length, 0, 0, static_cast<std::uint32_t>(stream.size()), basist::cDecodeFlagsNoDeblockFiltering))
        throw std::runtime_error("XUASTC tile: Basis Universal could not read its " + std::to_string(stream.size()) + " bytes as a " +
                                 std::to_string(length) + "-pixel 4x4 bitstream");
    write_pixels(rgba, length, format, pixels);
}
} // namespace IrisSlide
