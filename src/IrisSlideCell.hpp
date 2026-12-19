// Copyright (c) 2026 Aptix Bio
//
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
#include <span>
#include <string_view>

#include "IrisSlideFidelity.hpp"   // Fidelity::PEAK, an 8-bit value's range
#include "IrisSlideTiles.hpp"      // Cipher::CELL_SIDE, the public cell edge
#include "IrisSlideGeometry.hpp"   // RGB_BYTES
#include "IrisSIMDTensor.hpp"     // the tensor's packing

namespace IrisSlide::Model {

constexpr std::uint32_t CELL_SIDE   = Cipher::CELL_SIDE;       ///< a cell's edge in pixels, the public one
/// The contract tensor's named axes, [N, 48, H, W]: the batch and the tile's edge in cells, named so one model serves any
/// batch and any tile length; a session pins H and W to its tile's cells (RTM Encode_44).
constexpr std::string_view BATCH_AXIS = "N", CELLS_DOWN_AXIS = "H", CELLS_ACROSS_AXIS = "W";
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

// RTM Encode_19, Encode_29
/// @p tile's values, each / 255 in float32, into @p tensor in the model's [48, cells, cells] layout, a 4 x 4
/// space-to-depth of the tile (MODEL_CONTRACT_RGB_CORRECTIONS'): the layout ONNX Runtime runs the model on and the
/// trainer trains it on (TileBatched_45.17), one definition for both, packed by Iris::SIMD's kernel (TensorSimd_45.21).
inline void to_tensor (std::span<const std::uint8_t> tile, std::uint32_t tile_length, std::span<float> tensor) noexcept
{
    Iris::SIMD::tile_to_tensor_f32(tile.data(), tile_length, tensor.data());
}

// RTM Encode_29 (DeviceInference_45.27)
/// Whole RGB8 tiles @p tile_length a side, one after another in @p tiles, into @p tensor as the contract's input:
/// [tiles, 48, cells, cells] binary16 bits, each value / 255, the one tensor ONNX Runtime and a device's inference run
/// on (TensorInference). @p tensor holds as many values as @p tiles.
inline void to_contract (std::span<const std::uint8_t> tiles, std::uint32_t tile_length, std::span<std::uint16_t> tensor) noexcept
{
    const std::size_t bytes = tile_bytes(tile_length);
    for (std::size_t at = 0; at + bytes <= tiles.size(); at += bytes) Iris::SIMD::tile_to_tensor_f16(tiles.data() + at, tile_length, tensor.data() + at);
}

/// The contract's output, [tiles, 48, cells, cells] binary16 bits in @p tensor, into @p corrections as float32, RGB in
/// row order a tile after another; whether every value is finite. @p corrections holds as many values as @p tensor.
inline bool from_contract (std::span<const std::uint16_t> tensor, std::uint32_t tile_length, std::span<float> corrections) noexcept
{
    const std::size_t bytes = tile_bytes(tile_length);
    bool finite = true;
    for (std::size_t at = 0; at + bytes <= tensor.size(); at += bytes)
        finite = Iris::SIMD::tensor_f16_to_tile(tensor.data() + at, tile_length, corrections.data() + at) && finite;
    return finite;
}

} // namespace IrisSlide::Model
#endif /* IrisSlideCell_hpp */
