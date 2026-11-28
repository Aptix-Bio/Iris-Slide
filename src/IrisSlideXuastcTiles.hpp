//
//  IrisSlideXuastcTiles.hpp
//  Iris
//
//  A tile as one bare XUASTC LDR bitstream (ARCHITECTURE D11, D19, D31): the tile at full
//  resolution alone, since an XUASTC bitstream records no total length by which concatenated
//  levels could be split, encoded by Basis Universal's ASTC LDR encoder on the calling thread.
//
#ifndef IrisSlideXuastcTiles_hpp
#define IrisSlideXuastcTiles_hpp
#include <cstdint>
#include <span>
#include <vector>
#include "IrisSlideRetile.hpp"
#include "IrisSlideTypes.hpp"

namespace IrisSlide {
// RTM Encode_14
/// The ASTC block footprint an XUASTC tile is written in: 4x4, the footprint of every UASTC
/// tile and the one BC7 is transcoded to directly for every block (D19; decided 2026-11-28, D31,
/// with another footprint left until a reader takes it; IFE's OD-T3 leaves the footprint open).
constexpr std::uint32_t XUASTC_BLOCK_EDGE = 4;
/// The effort an encode's EFFORT_MIN maps to on Basis Universal's XUASTC scale (0 to 10): its own
/// default, 3, since its 0 disables subsets (decided 2026-11-28, D31).
constexpr std::uint32_t XUASTC_EFFORT_OFFSET = 3;

/// What encode_xuastc_tile writes: @p quality (QUALITY_MIN to QUALITY_MAX) is the DCT quality of
/// the weight grids, with no DCT at QUALITY_MAX; @p effort is EFFORT_MIN to EFFORT_MAX, Basis
/// Universal's XUASTC effort XUASTC_EFFORT_OFFSET + effort (both decided 2026-11-28, D31).
struct XuastcTileDesc {
    std::uint32_t quality = 0;
    Effort        effort  = EFFORT_DEFAULT;
};

/// @p rgba (RECUT_TILE² × 4 bytes) as one bare XUASTC LDR bitstream in the Full Zstd profile, 4x4
/// blocks, linear decode: stream version 1, its Actual Width and Height RECUT_TILE (IFE's
/// TILE_ENCODING_XUASTC). Encoded on the calling thread (a one-thread job pool), so the same tile
/// and @p desc give the same bytes on one build and CPU path (D24). Throws std::invalid_argument
/// naming the value for a wrong-sized tile, a quality or an effort outside its range, and
/// std::runtime_error when Basis Universal's encoder fails.
std::vector<std::uint8_t> encode_xuastc_tile (std::span<const std::uint8_t> rgba, const XuastcTileDesc& desc);
} // namespace IrisSlide
#endif /* IrisSlideXuastcTiles_hpp */
