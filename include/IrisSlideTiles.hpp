/**
 * @file IrisSlideTiles.hpp
 * @brief Reading one slide tile: what to read, what the read wrote, and the two calls.
 *
 * The terms are the Iris File Extension specification's (Definitions, Terms): a slide tile is a
 * square whose edge is the tile length (TILE_TABLE.TILE_LENGTH, one for the whole slide), layer 0
 * is the lowest resolution, a tile of a Z-stacked layer carries up to the layer's Z_PLANES focal
 * planes, its own count in its tile frame, and a NULL_TILE entry is a tile that is not encoded.
 * A focal plane is numbered by the AV1 stream's shown frames, in decode order; the specification
 * leaves how they map to focal depth open, and Iris-Slide's encoder writes them in Z order (its
 * ARCHITECTURE Q24).
 *
 * A read writes the tile in a TileLayout, Iris-Slide's own enumeration. The file's stored FORMAT
 * (Iris::Format, the Iris File Extension's pixel formats) records the slide's source layout, which
 * no decoder reads, so the layout a read writes has a type of its own (ARCHITECTURE D33).
 */
#ifndef IrisSlideTiles_hpp
#define IrisSlideTiles_hpp
#include <cstddef>
#include <cstdint>

#include "IrisFileTypes.hpp"
#include "IrisSlideTypes.hpp"
#include "IrisTypes.hpp"

namespace IrisSlide {
// RTM Decode_11, Decode_12
/// The layout a tile read writes. RGB8 and RGBA8 are 8-bit pixels, red first, row-major from the
/// upper left; RGBA8's alpha is opaque. ASTC_4X4 (LDR) and BC7 are GPU block layouts, 16 bytes
/// for each 4 x 4 pixels in raster order, which only a TILE_ENCODING_UASTC or
/// TILE_ENCODING_XUASTC tile is transcoded to (ARCHITECTURE D32, D33).
enum class TileLayout : std::uint8_t {
    RGB8,
    RGBA8,
    ASTC_4X4,
    BC7,
};

// RTM Api_04, Decode_08
/// The focal plane Iris-Slide shows when the caller names none. Today it is the middle plane; a
/// better choice changes no caller, and TileReadInfo::z_plane says which plane was read.
constexpr std::uint16_t Z_PLANE_SHOWN = 0xFFFF;
/// The greatest tile length read: a file declaring more is refused before anything is allocated
/// (TILE_LENGTH is 16-bit, and a tile of 65535 RGBA pixels square would be 16 GiB).
constexpr std::uint32_t TILE_LENGTH_MAX = 4096;

/// Which tile to read, and how.
struct TileReadDesc {
    Slide         slide   = nullptr;
    std::uint32_t layer   = 0;                        ///< from the lowest resolution, layer 0
    std::uint32_t tile    = 0;                        ///< within the layer, row-major from the upper left
    std::uint16_t z_plane = Z_PLANE_SHOWN;            ///< the focal plane: the stream's shown frame, from 0
    TileLayout    layout  = TileLayout::RGBA8;        ///< what the read writes
};

/// What a read of one tile writes; filled by the calls below.
struct TileReadInfo {
    std::uint32_t  length       = 0;                            ///< the tile length: pixels across and down
    std::size_t    bytes        = 0;                            ///< the tile in layout: length² pixels or ceil(length / 4)² blocks; 0 for a tile not encoded
    TileLayout     layout       = TileLayout::RGBA8;            ///< the layout written, as asked
    Iris::Encoding encoding     = Iris::TILE_ENCODING_UNDEFINED; ///< the tile byte-stream's encoding
    std::uint16_t  z_plane      = 0;                            ///< the focal plane read (asked for, for a tile not encoded)
    std::uint16_t  z_planes     = 0;                            ///< the focal planes the tile carries; 0 for a tile not encoded
    float          scale        = 0.f;                          ///< the layer's SCALE as the file records it
    std::uint64_t  global_index = 0;                            ///< the global tile index
    bool operator== (const TileReadInfo&) const = default;
};

/// What read_tile would write for @p desc, into @p info, with nothing decoded, so a caller can size
/// its buffer first. Fails as read_tile does for a tile the slide does not have, a focal plane the
/// tile does not carry, a layout not listed or one the tile's encoding is not transcoded to, or a
/// tile length above TILE_LENGTH_MAX.
[[nodiscard]] IRIS_EXPORT Iris::Result get_tile_read_info (const TileReadDesc& desc, TileReadInfo& info) noexcept;

/// Decodes the tile @p desc names into @p pixels and says what it wrote in @p info. A @p pixels
/// that holds a buffer is filled and its size set, and one whose capacity is below info.bytes is
/// refused naming both; an empty @p pixels receives a new buffer. A tile that is not encoded
/// (NULL_TILE) is a success with z_planes and bytes 0 and @p pixels empty. A failure Iris-Slide
/// finds is SlideError::TILE_UNREADABLE; one the Iris File Extension reports keeps its domain and
/// code. On failure @p pixels' contents are undefined. Safe on any thread.
[[nodiscard]] IRIS_EXPORT Iris::Result read_tile (const TileReadDesc& desc, Iris::Buffer& pixels, TileReadInfo& info) noexcept;
} // namespace IrisSlide
#endif /* IrisSlideTiles_hpp */
