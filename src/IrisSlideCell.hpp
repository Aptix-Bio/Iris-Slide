/**
 * @file IrisSlideCell.hpp
 * @brief The cell a slide's model and its cipher work in: its edge, its pixels and values, and the
 * cells and bytes of a tile.
 *
 * RTM Encode_19, Api_08
 *
 * A cell is CELL_SIDE x CELL_SIDE pixels of RGB, and a model meeting the Iris File Extension's
 * MODEL_CONTRACT_RGB_CORRECTIONS writes OUTPUTS corrections for each cell; a codebook entry and a
 * VQ index name one cell each. The reader (IrisSlideCipher.cpp, IrisSlideCipherAppend.cpp) needs
 * these alone, so they are kept apart from IrisSlideModel.hpp, whose trainer brings the encoder's
 * thread pool and scoring with it.
 *
 * The Iris Slide Encoder is licensed under the MIT software license.
 */
#ifndef IrisSlideCell_hpp
#define IrisSlideCell_hpp
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "IrisSlideFidelity.hpp"   // Fidelity::PEAK, an 8-bit value's range
#include "IrisSlideTiles.hpp"      // Cipher::CELL_SIDE, the public cell edge
#include "IrisSlideGeometry.hpp"   // RGB_BYTES

namespace IrisSlide::Model {

constexpr std::uint32_t CELL_SIDE   = Cipher::CELL_SIDE;       ///< a cell's edge in pixels, the public one
constexpr std::uint32_t CELL_PIXELS = CELL_SIDE * CELL_SIDE;   ///< 16 pixels a cell
constexpr std::uint32_t CHANNELS    = RGB_BYTES;               ///< red, green and blue a pixel
constexpr std::uint32_t OUTPUTS     = CELL_PIXELS * CHANNELS;  ///< 48 corrections a cell

/// A tile's edge in cells, its cells and its RGB8 bytes, for a tile length (TILE_TABLE.TILE_LENGTH,
/// any multiple of CELL_SIDE in IFE 1.1; 256 by the encoder's default).
constexpr std::uint32_t cells_across (std::uint32_t tile_length) noexcept { return tile_length / CELL_SIDE; }
constexpr std::uint32_t cells_of (std::uint32_t tile_length) noexcept { return cells_across(tile_length) * cells_across(tile_length); }
constexpr std::size_t   tile_bytes (std::uint32_t tile_length) noexcept { return std::size_t{tile_length} * tile_length * CHANNELS; }

/// The 8-bit value a viewer draws: @p decoded plus 255 times its @p correction plus its cell's codebook
/// @p entry in 8-bit units, clamped once to 0..255 and rounded to nearest, halves away from zero. The
/// encoder scores a slide (drawn_tile) and read_tile corrects a tile (correct_tile) through this one
/// formula, so a tile read back is the tile the encoder's log scored.
inline std::uint8_t drawn_value (std::uint8_t decoded, double correction, double entry) noexcept
{
    return static_cast<std::uint8_t>(
        std::lround(std::clamp(static_cast<double>(decoded) + Fidelity::PEAK * correction + entry, 0.0, Fidelity::PEAK)));
}

} // namespace IrisSlide::Model
#endif /* IrisSlideCell_hpp */
