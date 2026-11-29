//
//  IrisSlideGeometry.hpp
//  Iris
//
//  The shared geometry, defined once: the tile side, the bytes of each layout a read writes (8-bit
//  pixels and 16-byte 4 x 4 blocks), a source frame's shape, a layer's size, its tile counts, and
//  the size of its 2x reduction.
//
#ifndef IrisSlideGeometry_hpp
#define IrisSlideGeometry_hpp
#include <cstddef>
#include <cstdint>
#include <string>
#include <stdexcept>

#include "IrisSlideTiles.hpp"
#include "IrisTypes.hpp"

namespace IrisSlide {
/// The side of every tile the encoder makes, in pixels: Iris-Slide's tile length.
constexpr std::uint32_t RECUT_TILE = 256;
/// Bytes per pixel of interleaved 8-bit RGB (a decoded source frame) and RGBA (a tile).
constexpr std::size_t RGB_BYTES  = 3;
constexpr std::size_t RGBA_BYTES = 4;
/// The bytes of one plane of one RGBA8 tile.
constexpr std::size_t TILE_BYTES = std::size_t{RECUT_TILE} * RECUT_TILE * RGBA_BYTES;
// RTM Decode_11
/// A 4 x 4 block of 16 bytes: the unit of a UASTC LDR 4x4 stream (IFE's TILE_ENCODING_UASTC) and of
/// the ASTC 4x4 and BC7 layouts a block tile is transcoded to.
constexpr std::uint32_t BLOCK_EDGE  = 4;
constexpr std::size_t   BLOCK_BYTES = 16;
/// Blocks across a side of @p length pixels, a partial block at the edge counted as one.
constexpr std::uint32_t blocks_across (std::uint32_t length) noexcept
{
    return (length + BLOCK_EDGE - 1) / BLOCK_EDGE;
}
/// Whether @p layout is a GPU block layout, which only a UASTC or XUASTC tile's read writes (D32).
constexpr bool is_block_layout (TileLayout layout) noexcept
{
    switch (layout) {
        case TileLayout::RGB8:
        case TileLayout::RGBA8:    return false;
        case TileLayout::ASTC_4X4:
        case TileLayout::BC7:      return true;
    }
    return false;
}
/// Bytes per pixel of @p layout: 0 for a block layout and for a value no member names.
constexpr std::size_t bytes_per_pixel (TileLayout layout) noexcept
{
    switch (layout) {
        case TileLayout::RGB8:     return RGB_BYTES;
        case TileLayout::RGBA8:    return RGBA_BYTES;
        case TileLayout::ASTC_4X4:
        case TileLayout::BC7:      break;
    }
    return 0;
}
/// The bytes a @p length-pixel tile takes in @p layout: length² pixels, or blocks_across(length)²
/// blocks of BLOCK_BYTES; 0 for a value no member names.
constexpr std::size_t tile_bytes (TileLayout layout, std::uint32_t length) noexcept
{
    if (!is_block_layout(layout)) return std::size_t{length} * length * bytes_per_pixel(layout);
    const std::size_t across = blocks_across(length);
    return across * across * BLOCK_BYTES;
}
/// @p layout as TileLayout spells it, or its number when no member names it, for a refusal.
inline std::string layout_name (TileLayout layout)
{
    switch (layout) {
        case TileLayout::RGB8:     return "RGB8";
        case TileLayout::RGBA8:    return "RGBA8";
        case TileLayout::ASTC_4X4: return "ASTC_4X4";
        case TileLayout::BC7:      return "BC7";
    }
    return std::to_string(int(layout));
}
/// Bytes per pixel of @p layout, a decoder's pixel stride; throws std::runtime_error naming it when
/// it is not RGB8 or RGBA8. Red, green and blue are the first three bytes of a pixel in both.
inline std::size_t pixel_channels (TileLayout layout)
{
    if (const std::size_t channels = bytes_per_pixel(layout)) return channels;
    throw std::runtime_error("tile layout " + layout_name(layout) + " is not 8-bit RGB or RGBA");
}
// RTM Decode_12
/// The layout an Iris::Format names where an Iris-Headers struct or an image call carries one
/// (SlideTileReadInfo, AssociatedImageReadInfo, an image's compress or decompress). Throws
/// std::runtime_error naming the value for any but FORMAT_R8G8B8 and FORMAT_R8G8B8A8, since
/// Iris-Slide writes no blue-first order (decided 2026-11-28, D33).
inline TileLayout layout_of (Iris::Format format)
{
    switch (format) {
        case Iris::FORMAT_R8G8B8:   return TileLayout::RGB8;
        case Iris::FORMAT_R8G8B8A8: return TileLayout::RGBA8;
        case Iris::FORMAT_UNDEFINED:
        case Iris::FORMAT_B8G8R8:
        case Iris::FORMAT_B8G8R8A8: break;
    }
    throw std::runtime_error("pixel format " + std::to_string(int(format)) + " is neither FORMAT_R8G8B8 (" +
                             std::to_string(int(Iris::FORMAT_R8G8B8)) + ") nor FORMAT_R8G8B8A8 (" +
                             std::to_string(int(Iris::FORMAT_R8G8B8A8)) + "), the two orders Iris-Slide takes");
}
/// A tile's alpha: every pixel opaque. Named ALPHA_OPAQUE since <wingdi.h> defines OPAQUE as a macro.
constexpr std::uint8_t ALPHA_OPAQUE = 0xFF;

// RTM Dicom_05
/// The pixel size an instance declares for each of its frames (DICOM Columns and Rows).
struct FrameShape {
    std::uint32_t columns = 0;
    std::uint32_t rows    = 0;
};

/// A layer's size in pixels.
struct LayerSize {
    std::uint64_t width  = 0;
    std::uint64_t height = 0;
};
/// Tiles across and down a layer of @p layer's size.
constexpr std::uint32_t tiles_across (LayerSize layer) noexcept
{
    return static_cast<std::uint32_t>((layer.width + RECUT_TILE - 1) / RECUT_TILE);
}
constexpr std::uint32_t tiles_down (LayerSize layer) noexcept
{
    return static_cast<std::uint32_t>((layer.height + RECUT_TILE - 1) / RECUT_TILE);
}
/// The size of the layer a 2x reduction of @p layer makes: output pixel i covers source pixels
/// 2i and 2i+1.
constexpr LayerSize reduced (LayerSize layer) noexcept
{
    return {.width = (layer.width + 1) / 2, .height = (layer.height + 1) / 2};
}
} // END IRIS SLIDE NAMESPACE
#endif /* IrisSlideGeometry_hpp */
