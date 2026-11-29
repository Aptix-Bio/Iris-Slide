//
//  IrisSlideBlockDecode.cpp
//  Iris
//
// RTM Decode_11
#include "IrisSlideBlockDecode.hpp"

#include <bit>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>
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

/// Basis Universal's output for @p layout: a GPU block layout written as it comes, or RGBA8 for
/// write_pixels to lay out.
basist::transcoder_texture_format target_of(TileLayout layout)
{
    switch (layout) {
        case TileLayout::ASTC_4X4: return basist::transcoder_texture_format::cTFASTC_LDR_4x4_RGBA;
        case TileLayout::BC7:      return basist::transcoder_texture_format::cTFBC7_RGBA;
        case TileLayout::RGB8:
        case TileLayout::RGBA8:    return basist::transcoder_texture_format::cTFRGBA32;
    }
    throw std::runtime_error("tile layout " + layout_name(layout) + " is not RGB8, RGBA8, ASTC_4X4 or BC7");
}

/// Where a transcode of a @p length-pixel tile in @p layout writes, and how many blocks or pixels
/// Basis Universal is told it holds: @p pixels itself for a block layout, else @p rgba, an RGBA8
/// scratch that write_pixels lays out. Throws naming both sizes when @p pixels is not the tile's.
struct Destination { std::uint8_t* data; std::uint32_t units; };
Destination destination_of(TileLayout layout, std::uint32_t length, std::span<std::uint8_t> pixels, std::vector<std::uint8_t>& rgba)
{
    const std::size_t bytes = tile_bytes(layout, length);
    if (!bytes) throw std::runtime_error("tile layout " + layout_name(layout) + " is not RGB8, RGBA8, ASTC_4X4 or BC7");
    if (pixels.size() != bytes)
        throw std::runtime_error("a block-compressed tile of " + std::to_string(length) + " pixels in " + layout_name(layout) +
                                 " takes " + std::to_string(bytes) + " bytes; " + std::to_string(pixels.size()) + " were given");
    const std::uint32_t across = blocks_across(length);
    if (is_block_layout(layout)) return {pixels.data(), across * across};
    rgba.resize(std::size_t{length} * length * RGBA_BYTES);
    return {rgba.data(), length * length};
}

// RTM Decode_11
/// The width and height an XUASTC stream's own header records, read without decoding a block:
/// Basis Universal calls the init callback once it has read them, and the callback stops the
/// decode, so the call's own result is false by design. Both are 0 when no header could be read.
std::pair<std::uint32_t, std::uint32_t> xuastc_size(std::span<const std::uint8_t> stream)
{
    basist::xuastc_decoded_image header;
    const auto stop = [](std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t, bool, float, bool, void*) { return false; };
    header.decode(stream.data(), static_cast<std::uint32_t>(stream.size()), stop, nullptr, nullptr, nullptr);
    return {header.m_actual_width, header.m_actual_height};
}

/// @p rgba (length² RGBA8) into @p pixels in @p layout, its size checked by destination_of.
void write_pixels(const std::vector<std::uint8_t>& rgba, std::uint32_t length, TileLayout layout, std::span<std::uint8_t> pixels)
{
    const std::size_t channels = pixel_channels(layout);
    const std::size_t count = std::size_t{length} * length;
    for (std::size_t i = 0; i < count; ++i)
        std::memcpy(&pixels[i * channels], &rgba[i * RGBA_BYTES], channels);
}
} // namespace

void decode_uastc_tile (std::span<const std::uint8_t> stream, std::uint32_t length, std::uint32_t mip_levels,
                        TileLayout layout, std::span<std::uint8_t> pixels)
{
    const std::uint32_t levels = mip_levels ? mip_levels : 1;   // IFE: 0 and 1 mean level 0 alone
    // A tile carries bit_width(length / 4) levels down to one block, compared before any level is
    // sized, since a 16-bit MIP_LEVELS would otherwise shift a 32-bit length by 32 or more.
    if (length < BLOCK_EDGE || levels > static_cast<std::uint32_t>(std::bit_width(length / BLOCK_EDGE)))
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
    const std::uint32_t across = blocks_across(length);
    const auto level0 = static_cast<std::uint32_t>(uastc_level_bytes(length, 0));
    std::vector<std::uint8_t> rgba;
    const Destination out = destination_of(layout, length, pixels, rgba);
    basist::basisu_lowlevel_uastc_ldr_4x4_transcoder transcoder;
    if (!transcoder.transcode_image(target_of(layout), out.data, out.units, blocks.data(), level0,
                                    across, across, length, length, 0, 0, level0))
        throw std::runtime_error("UASTC tile: Basis Universal refused level 0's " + std::to_string(level0) + " bytes of blocks");
    if (!is_block_layout(layout)) write_pixels(rgba, length, layout, pixels);
}

void decode_xuastc_tile (std::span<const std::uint8_t> stream, std::uint32_t length, TileLayout layout,
                         std::span<std::uint8_t> pixels)
{
    initialise_transcoder();
    // D3: the stream's own size, compared with the file's tile length before any block is decoded.
    const auto [width, height] = xuastc_size(stream);
    if (width == 0 && height == 0)
        throw std::runtime_error("XUASTC tile: no XUASTC LDR header could be read from its " + std::to_string(stream.size()) + " bytes");
    if (width != length || height != length)
        throw std::runtime_error("XUASTC tile: its header records " + std::to_string(width) + " x " + std::to_string(height) +
                                 " pixels where the tile length is " + std::to_string(length));
    const std::uint32_t across = blocks_across(length);
    std::vector<std::uint8_t> rgba;
    const Destination out = destination_of(layout, length, pixels, rgba);
    basist::basisu_lowlevel_xuastc_ldr_transcoder transcoder;
    // The stream's header names its decode profile; a bare stream records no deblocking choice, and
    // Basis Universal applies one only above 4x4 (`BASISU_DEBLOCKING_BLOCK_SIZE_THRESHOLD`, 80 texels).
    if (!transcoder.transcode_image(basist::basis_tex_format::cXUASTC_LDR_4x4, true, target_of(layout),
                                    out.data, out.units, stream.data(), static_cast<std::uint32_t>(stream.size()), across, across,
                                    length, length, 0, 0, static_cast<std::uint32_t>(stream.size()), basist::cDecodeFlagsNoDeblockFiltering))
        throw std::runtime_error("XUASTC tile: Basis Universal could not read its " + std::to_string(stream.size()) + " bytes as a " +
                                 std::to_string(length) + "-pixel 4x4 bitstream");
    if (!is_block_layout(layout)) write_pixels(rgba, length, layout, pixels);
}
} // namespace IrisSlide
