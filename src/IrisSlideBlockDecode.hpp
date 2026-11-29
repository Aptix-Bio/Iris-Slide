//
//  IrisSlideBlockDecode.hpp
//  Iris
//
//  UASTC and XUASTC tiles read back to 8-bit RGB or RGBA, or transcoded to ASTC 4x4 or BC7 blocks
//  (ARCHITECTURE D11, D19, D32, D33): a UASTC tile's one Zstandard frame checked against the levels
//  the tile table declares and its level 0 transcoded; an XUASTC tile's bitstream transcoded with
//  its header's decode profile. Every step runs on the calling thread.
//
#ifndef IrisSlideBlockDecode_hpp
#define IrisSlideBlockDecode_hpp
#include <cstddef>
#include <cstdint>
#include <span>
#include "IrisSlideGeometry.hpp"
#include "IrisSlideTiles.hpp"

namespace IrisSlide {
// RTM Decode_11
/// The bytes of level @p level of a @p length-pixel UASTC tile: blocks_across(length >> level)²
/// blocks of BLOCK_BYTES.
constexpr std::size_t uastc_level_bytes (std::uint32_t length, std::uint32_t level) noexcept
{
    const std::size_t across = blocks_across(length >> level);
    return across * across * BLOCK_BYTES;
}

/// @p stream, a UASTC tile of @p length pixels whose tile table declares @p mip_levels (0 and 1 both
/// mean level 0 alone), as level 0 in @p layout into @p pixels, sized as tile_bytes gives. Throws
/// std::runtime_error naming what the stream holds when it is not exactly one Zstandard frame whose
/// content is the declared levels' blocks, or when a level's coarsest side is under one block, and
/// when Basis Universal refuses the blocks or @p pixels is another size.
void decode_uastc_tile (std::span<const std::uint8_t> stream, std::uint32_t length, std::uint32_t mip_levels,
                        TileLayout layout, std::span<std::uint8_t> pixels);

/// @p stream, an XUASTC tile of @p length pixels in 4x4 blocks, in @p layout into @p pixels (sized
/// as tile_bytes gives), read as Basis Universal's low-level transcoder reads it: the stream's own header naming
/// its decode profile, no deblocking filter. Throws std::runtime_error naming the stream's size when
/// Basis Universal cannot read its header or blocks, both sizes when the header records another
/// width or height than @p length, and the sizes when @p pixels is another size.
void decode_xuastc_tile (std::span<const std::uint8_t> stream, std::uint32_t length, TileLayout layout,
                         std::span<std::uint8_t> pixels);
} // namespace IrisSlide
#endif /* IrisSlideBlockDecode_hpp */
