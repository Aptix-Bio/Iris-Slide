/**
 * @file IrisSlideTiles.hpp
 * @brief Reading one slide tile: what to read, what the read wrote, and the calls. A call named
 * `read_*` decodes; one named `get_*` hands back what the file stores, its stream still encoded.
 *
 * The terms are the Iris File Extension specification's (Definitions, Terms): a slide tile is a
 * square whose edge is the tile length (TILE_TABLE.TILE_LENGTH, one for the whole slide), layer 0
 * is the lowest resolution, a tile of a Z-stacked layer carries up to the layer's Z_PLANES focal
 * planes, its own count in its tile frame, and a NULL_TILE entry is a tile that is not encoded.
 * A focal plane is numbered by the AV1 stream's shown frames, in decode order; the specification
 * leaves how they map to focal depth open, and Iris-Slide's encoder writes them in Z order (its
 * ARCHITECTURE Q24).
 */
#ifndef IrisSlideTiles_hpp
#define IrisSlideTiles_hpp
#include <cstddef>
#include <cstdint>
#include <span>

#include "IrisFileTypes.hpp"
#include "IrisSlideTypes.hpp"
#include "IrisTypes.hpp"

namespace IrisSlide {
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
    Iris::Format  format  = Iris::FORMAT_R8G8B8A8;    ///< the pixels' layout: 8-bit RGB, BGR, RGBA or BGRA
};

/// What a read of one tile writes; filled by the calls below.
struct TileReadInfo {
    std::uint32_t  length       = 0;                            ///< the tile length: pixels across and down
    std::size_t    bytes        = 0;                            ///< length x length pixels of format; 0 for a tile not encoded
    Iris::Format   format       = Iris::FORMAT_UNDEFINED;       ///< the pixels' layout, as asked
    Iris::Encoding encoding     = Iris::TILE_ENCODING_UNDEFINED; ///< the tile byte-stream's encoding
    std::uint16_t  z_plane      = 0;                            ///< the focal plane read (asked for, for a tile not encoded)
    std::uint16_t  z_planes     = 0;                            ///< the focal planes the tile carries; 0 for a tile not encoded
    float          scale        = 0.f;                          ///< the layer's SCALE as the file records it
    std::uint64_t  global_index = 0;                            ///< the global tile index
    bool operator== (const TileReadInfo&) const = default;
};

// RTM Api_07
/// What get_tile hands back: the tile's stream as the file stores it, and what TileReadInfo says of
/// the same tile. @p stream is weak and read-only: it wraps the bytes in place in the slide's mapping
/// of the file, copied nowhere, valid while the slide is open (while any copy of its Slide lives),
/// and a write through it faults on the read-only mapping. Nothing is decoded, so there is no pixel
/// layout or focal plane read: an AV1 tile's focal planes are all in its one stream.
struct TileGetInfo {
    Iris::Buffer   stream       = nullptr;                      ///< weak over the mapped bytes; empty for a tile not encoded
    std::uint32_t  length       = 0;                            ///< the tile length: pixels across and down
    std::size_t    bytes        = 0;                            ///< the stream's length; 0 for a tile not encoded
    Iris::Encoding encoding     = Iris::TILE_ENCODING_UNDEFINED; ///< the tile byte-stream's encoding
    std::uint16_t  z_planes     = 0;                            ///< the focal planes the stream carries; 0 for a tile not encoded
    float          scale        = 0.f;                          ///< the layer's SCALE as the file records it
    std::uint64_t  global_index = 0;                            ///< the global tile index
};

/// What read_tile would write for @p desc, into @p info, with nothing decoded, so a caller can size
/// its buffer first. Fails as read_tile does for a tile the slide does not have, a focal plane the
/// tile does not carry, a format not listed, or a tile length above TILE_LENGTH_MAX.
[[nodiscard]] IRIS_EXPORT Iris::Result get_tile_read_info (const TileReadDesc& desc, TileReadInfo& info) noexcept;

/// Decodes the tile @p desc names into @p pixels and says what it wrote in @p info. A @p pixels
/// that holds a buffer is filled and its size set, and one whose capacity is below info.bytes is
/// refused naming both; an empty @p pixels receives a new buffer. A tile that is not encoded
/// (NULL_TILE) is a success with z_planes and bytes 0 and @p pixels empty. A failure Iris-Slide
/// finds is SlideError::TILE_UNREADABLE; one the Iris File Extension reports keeps its domain and
/// code. On failure @p pixels' contents are undefined. Safe on any thread.
[[nodiscard]] IRIS_EXPORT Iris::Result read_tile (const TileReadDesc& desc, Iris::Buffer& pixels, TileReadInfo& info) noexcept;

/// Hands back the tile @p desc names as the file stores it, still encoded, into @p info, with
/// nothing decoded or copied (TileGetInfo). Reads @p desc's slide, layer and tile; its format and
/// focal plane are not read, so one desc serves this call and read_tile. A tile that is not encoded
/// (NULL_TILE) is a success with no stream, no bytes and no focal planes. A layer or tile the slide
/// does not have, a tile length above TILE_LENGTH_MAX, and a frame recording several focal planes
/// under an encoding that carries one are refused with the errors read_tile gives for them. A failure
/// leaves @p info unchanged. Safe on any thread.
[[nodiscard]] IRIS_EXPORT Iris::Result get_tile (const TileReadDesc& desc, TileGetInfo& info) noexcept;
// RTM Api_08
/// Which layer's augmentation to get: the model, codebook and VQ indices a slide carries for its
/// tiles beyond their encoded streams.
struct AugmentationGetDesc {
    Slide         slide = nullptr;
    std::uint32_t layer = 0;                  ///< from the lowest resolution, layer 0
};
/// What get_augmentation hands back for the layer: the entry serving it, its layer range and its
/// slots. Each buffer is weak and read-only, valid while the slide is open (while any copy of its
/// Slide lives). A slot the slide leaves empty is empty here, and so is every slot after it: a
/// codebook is carried only with a model, and indices only with a codebook.
struct AugmentationGetInfo {
    std::uint32_t first_layer      = 0;       ///< the layers the entry serves; 0 and 0 when none serves this one
    std::uint32_t last_layer       = 0;
    std::uint16_t model_contract   = 0;       ///< the Iris File Extension's model contract; 0: no model
    Iris::Buffer  model            = nullptr; ///< the ONNX model's bytes as stored
    std::uint32_t codebook_entries = 0;       ///< K, entry 0 all zero; 0: no codebook
    std::uint16_t codebook_values  = 0;       ///< D, values an entry: 48 under model contract 1
    std::uint8_t  codebook_dtype   = 0;       ///< the Iris File Extension's codebook value type: 1 int8, 2 fp16
    float         codebook_scale   = 0.f;     ///< a stored value times this is a correction in 8-bit units
    Iris::Buffer  codebook         = nullptr; ///< K x D stored values, entry by entry
    bool          tile_indices     = false;   ///< the layer's tiles carry VQ indices (read_tile_indices)
};
/// What read_tile_indices wrote.
struct TileIndicesInfo {
    std::uint32_t cells  = 0;                 ///< (tile length / 4) squared indices written, row-major over the tile's 4 x 4 cells
    bool          stored = false;             ///< false: the tile carries no indices and every one written is 0
};
/// Hands back the augmentation serving @p desc's layer, as stored, into @p info. A slide or layer
/// with none is a success with every field empty, so the tiles are drawn as decoded. A slide whose
/// augmentation cannot be read is refused with SlideError::SLIDE_INFO_UNREADABLE naming the field
/// and its value; its tiles still read. A failure leaves @p info unchanged. Safe on any thread.
[[nodiscard]] IRIS_EXPORT Iris::Result get_augmentation (const AugmentationGetDesc& desc, AugmentationGetInfo& info) noexcept;
/// Writes the VQ index of each 4 x 4 cell of the tile @p desc names into the first info.cells entries
/// of @p indices, and what it wrote into @p info; a tile with none writes zeros, entry 0. It reads
/// @p desc's slide, layer and tile; its format and focal plane are not read, so one desc serves this
/// call and read_tile. A span shorter than the tile's cells is refused naming both; a tile length
/// that is not a multiple of 4, a tile the slide does not have, an index past the codebook or
/// indices that cannot be read are SlideError::TILE_UNREADABLE. Safe on any thread.
[[nodiscard]] IRIS_EXPORT Iris::Result read_tile_indices (const TileReadDesc& desc, std::span<std::uint16_t> indices,
                                                          TileIndicesInfo& info) noexcept;
} // namespace IrisSlide
#endif /* IrisSlideTiles_hpp */
