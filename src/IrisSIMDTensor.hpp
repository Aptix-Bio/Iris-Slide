// Copyright (c) 2026 Aptix Bio
//
/**
 * @file IrisSIMDTensor.hpp
 * @brief The cipher's per-tile loops as Highway kernels in Iris::SIMD (TensorSimd_45.21, decided 2026-12-11): a tile packed
 * into the model's [48, cells, cells] tensor and unpacked from it, and a row of drawn values scored against its source.
 *
 * RTM Encode_19, Encode_25, Encode_29
 *
 * Each kernel is compiled for every attainable target (foreach_target.h) and chosen at run time (HWY_DYNAMIC_DISPATCH),
 * as the pyramid's reduction is (ARCHITECTURE D16), and gives the scalar formula's bits on every target, which the tests
 * check target by target (tests/simd_tensor_test.cpp): v / 255 is an IEEE division in float32 and its binary16 a
 * round-to-nearest-even demotion of a normal value, as IFE's float_to_half rounds it; a drawn value is Model::drawn_value's
 * double arithmetic, multiply then add with no fused multiply-add, rounded half away from zero as std::lround rounds.
 *
 * The tensor's layout is MODEL_CONTRACT_RGB_CORRECTIONS': value (r * 4 + c) * 3 + ch of the cell holding pixel (r, c)
 * is channel (r * 4 + c) * 3 + ch, then the cell's row and column, a 4 x 4 space-to-depth of the tile.
 *
 * The Iris Slide Encoder is licensed under the MIT software license.
 */
#ifndef IrisSIMDTensor_hpp
#define IrisSIMDTensor_hpp
#include <cstddef>
#include <cstdint>

namespace Iris::SIMD {

/// @p tile, RGB8 @p length a side in row order, into @p tensor as binary16 bits, each value / 255, in the model's layout:
/// the contract's input for one tile. @p length a multiple of 4.
void tile_to_tensor_f16 (const std::uint8_t* tile, std::uint32_t length, std::uint16_t* tensor) noexcept;

/// @p tile into @p tensor as float32, each value / 255, in the model's layout: the trainer's input for one tile.
void tile_to_tensor_f32 (const std::uint8_t* tile, std::uint32_t length, float* tensor) noexcept;

/// @p tensor, a tile's binary16 corrections in the model's layout, into @p tile as float32 in RGB row order; whether
/// every value is finite.
bool tensor_f16_to_tile (const std::uint16_t* tensor, std::uint32_t length, float* tile) noexcept;

/// @p count drawn values, each Model::drawn_value(decoded, correction, entry), into @p drawn when it is not null; their
/// squared error against @p source summed when it is not null, else 0. @p entries one a value, or null for none.
std::uint64_t drawn_values (const std::uint8_t* decoded, const float* corrections, const double* entries, const std::uint8_t* source,
                            std::uint8_t* drawn, std::size_t count) noexcept;

/// The Highway target the kernels dispatch to on this CPU, for the tests and the log.
const char* tensor_target_name () noexcept;

} // namespace Iris::SIMD
#endif /* IrisSIMDTensor_hpp */
