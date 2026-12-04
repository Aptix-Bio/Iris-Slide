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
#include <cstddef>
#include <cstdint>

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

} // namespace IrisSlide::Model
#endif /* IrisSlideCell_hpp */
