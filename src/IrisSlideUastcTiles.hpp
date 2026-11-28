//
//  IrisSlideUastcTiles.hpp
//  Iris
//
//  A tile as UASTC LDR 4x4 blocks (ARCHITECTURE D11, D19, D23): the tile's mip levels, each the
//  bicubic reduction of the level above (D15), packed block by block in raster order by Basis
//  Universal on the calling thread, then held in one Zstandard frame, finest level first, so a
//  reader computes each level's offset from TILE_LENGTH and MIP_LEVELS alone.
//
#ifndef IrisSlideUastcTiles_hpp
#define IrisSlideUastcTiles_hpp
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>
#include "IrisSlideRetile.hpp"
#include "IrisSlideTypes.hpp"

namespace IrisSlide {
// RTM Encode_14
/// One UASTC LDR 4x4 block: 16 bytes for 4 x 4 pixels.
constexpr std::size_t   UASTC_BLOCK_BYTES = 16;
constexpr std::uint32_t UASTC_BLOCK_EDGE  = 4;
/// The most mip levels a RECUT_TILE tile carries: its coarsest level is one block (256 >> 6 = 4).
constexpr std::uint32_t UASTC_LEVELS_MAX  = 7;
/// The efforts a UASTC encode takes, Basis Universal's pack levels from cPackUASTCLevelFastest (0)
/// to cPackUASTCLevelVerySlow (4) (decided 2026-11-28, D30).
constexpr Effort UASTC_EFFORT_MAX = 4;
/// The Zstandard level the levels' blocks are compressed at (decided 2026-11-28, D30; its size and
/// time against other levels to measure).
constexpr int UASTC_ZSTD_LEVEL = 9;

/// What encode_uastc_tile writes: @p quality (QUALITY_MIN to QUALITY_MAX) sets the rate-distortion
/// pass's lambda, 0.05 x (QUALITY_MAX - quality), Basis Universal's default of 0.5 at quality 90
/// and no pass at QUALITY_MAX (decided 2026-11-28, D30; Encode_07's size parity to measure);
/// @p mip_levels is TILE_TABLE.MIP_LEVELS, 1 to UASTC_LEVELS_MAX; @p effort is 0 to
/// UASTC_EFFORT_MAX.
struct UastcTileDesc {
    std::uint32_t quality    = 0;
    std::uint32_t mip_levels = 1;
    Effort        effort     = EFFORT_DEFAULT;
};

/// Builds Basis Universal's encoder and transcoder tables, once per process, before a UASTC or
/// XUASTC tile is encoded; throws std::runtime_error when they fail to build.
void initialise_basis_universal ();

/// The mip levels the layer step needs and the encoder writes unless its caller names another
/// count: round(log2(step)) + 1, so a viewer between two layers has levels down to the coarser
/// layer's resolution (D11; TileMipLevels_28.4). @p layer_step is a power of two from 2 (D20).
std::uint32_t default_mip_levels (std::uint32_t layer_step);

/// The bytes of level @p level of a @p length-pixel tile: ceil((length >> level) / 4)² blocks.
std::size_t uastc_level_bytes (std::uint32_t length, std::uint32_t level) noexcept;

/// The RGBA8 pixels of each of @p mip_levels levels of @p rgba (RECUT_TILE² × 4 bytes), level 0
/// the tile itself and each later level the 2x reduction of D15 of the one above, with pixels
/// beyond the level's edge clamped to it, so the tile reads nothing of its neighbours. Throws
/// std::invalid_argument for a wrong-sized tile or a level count outside 1 to UASTC_LEVELS_MAX.
std::vector<std::vector<std::uint8_t>> uastc_tile_levels (std::span<const std::uint8_t> rgba, std::uint32_t mip_levels);

/// @p rgba (RECUT_TILE² × 4 bytes) as one Zstandard frame of its UASTC LDR 4x4 blocks: every level
/// of uastc_tile_levels back to back, finest first, each level's blocks in raster order, the
/// frame's header recording its content size. The same tile and @p desc give the same bytes on
/// one build and CPU path (D24): every step runs on the calling thread. Throws
/// std::invalid_argument naming the value for a wrong-sized tile, a level count, a quality or an
/// effort outside its range, and std::runtime_error naming the library's error when a step fails.
std::vector<std::uint8_t> encode_uastc_tile (std::span<const std::uint8_t> rgba, const UastcTileDesc& desc);
} // namespace IrisSlide
#endif /* IrisSlideUastcTiles_hpp */
