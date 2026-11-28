//
//  IrisSlideBlockDecode.hpp
//  Iris
//
//  UASTC and XUASTC tiles read back to 8-bit RGB or RGBA (ARCHITECTURE D11, D19, D32): a UASTC
//  tile's one Zstandard frame checked against the levels the tile table declares and its level 0
//  transcoded; an XUASTC tile's bitstream transcoded with its header's decode profile. Every step
//  runs on the calling thread.
//
#ifndef IrisSlideBlockDecode_hpp
#define IrisSlideBlockDecode_hpp
#include <cstddef>
#include <cstdint>
#include <span>
#include "IrisTypes.hpp"

namespace IrisSlide {
// RTM Decode_11
/// One UASTC LDR 4x4 block: 16 bytes for 4 x 4 pixels (IFE's TILE_ENCODING_UASTC).
constexpr std::size_t   UASTC_BLOCK_BYTES = 16;
constexpr std::uint32_t UASTC_BLOCK_EDGE  = 4;

/// The bytes of level @p level of a @p length-pixel tile: ceil((length >> level) / 4)² blocks.
constexpr std::size_t uastc_level_bytes (std::uint32_t length, std::uint32_t level) noexcept
{
    const std::size_t across = ((length >> level) + UASTC_BLOCK_EDGE - 1) / UASTC_BLOCK_EDGE;
    return across * across * UASTC_BLOCK_BYTES;
}

/// @p stream, a UASTC tile of @p length pixels whose tile table declares @p mip_levels (0 and 1 both
/// mean level 0 alone), as level 0's pixels in @p format into @p pixels (length² × its bytes per
/// pixel). Throws std::runtime_error naming what the stream holds when it is not exactly one
/// Zstandard frame whose content is the declared levels' blocks, or when a level's coarsest side
/// is under one block, and when Basis Universal refuses the blocks.
void decode_uastc_tile (std::span<const std::uint8_t> stream, std::uint32_t length, std::uint32_t mip_levels,
                        Iris::Format format, std::span<std::uint8_t> pixels);

/// @p stream, an XUASTC tile of @p length pixels in 4x4 blocks, as its pixels in @p format into
/// @p pixels, read as Basis Universal's low-level transcoder reads it: the stream's own header naming its decode
/// profile, no deblocking filter. Throws std::runtime_error naming the stream's size when Basis
/// Universal cannot read it.
void decode_xuastc_tile (std::span<const std::uint8_t> stream, std::uint32_t length, Iris::Format format,
                         std::span<std::uint8_t> pixels);
} // namespace IrisSlide
#endif /* IrisSlideBlockDecode_hpp */
