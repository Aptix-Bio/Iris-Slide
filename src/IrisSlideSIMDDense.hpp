/**
 * @file IrisSlideSIMDDense.hpp
 * @brief A dense layer over many rows at once, in Iris::SIMD, through Highway (InferenceBatched_45.2).
 *
 * RTM Encode_29
 *
 * The reference model's forward pass is two dense layers over a tile's cells (IrisSlideModel.hpp),
 * and its backward pass will reuse the same arithmetic. The kernel sits in Iris::SIMD beside
 * Iris-Headers' kernels and follows their conventions (snake_case, noexcept, an Iris::Result that
 * refuses with HeadersError::SIMD_INVALID_ARGUMENT naming the value), so it can move to Iris-Headers
 * unchanged when another repository needs it.
 *
 * ARCHITECTURE D40: the CPU's forward pass gives the same bits on every machine, the goldens' check.
 * A vector holds consecutive units of one row, and four rows share each weight vector loaded, so each
 * output is its bias and then each input's product added in input order, the order the scalar loop adds
 * them in, each product and each add rounded on its own (the file is compiled without contraction,
 * CMakeLists.txt). IEEE 754 rounds each lane's operation as it rounds the scalar one, so every target
 * gives the scalar loop's bits; a sum split across lanes would reassociate it and change its last bits.
 *
 * The Iris Slide Encoder is licensed under the MIT software license.
 */
#ifndef IrisSlideSIMDDense_hpp
#define IrisSlideSIMDDense_hpp
#include <cstdint>
#include <span>
#include <vector>

#include "IrisTypes.hpp"

namespace Iris {
namespace SIMD {

/// A layer's units are counted in steps of this: 16 lanes at most, and every smaller power of two a
/// target's vector holds, divide it, so a layer fills whole vectors on every target. A target whose
/// lane count does not divide a layer's units is refused by name (dense_forward).
constexpr std::uint32_t DENSE_UNITS_STEP = 16;

/// A dense layer: `weights[i * units + u]` from input i to unit u, then `bias[u]`, then ReLU if `relu`
/// (0 for a sum below 0, the sum itself otherwise, as std::max(sum, 0.0F) takes it).
struct DenseLayer {
    std::span<const float> weights;   ///< inputs x units
    std::span<const float> bias;      ///< units
    std::uint32_t          inputs = 0;
    std::uint32_t          units  = 0;   ///< a positive multiple of DENSE_UNITS_STEP
    bool                   relu   = false;
};

/**
 * @brief Each row's units through @p layer: `out[r * units + u] = bias[u] + Σ_i in[r * inputs + i] *
 * weights[i * units + u]`, the sum in input order, then ReLU where the layer has it.
 *
 * The best target the running CPU offers is chosen at run time.
 *
 * @param in The rows' inputs, whole rows of `layer.inputs` values.
 * @param out As many rows of `layer.units` values.
 * @return Success, or SIMD_INVALID_ARGUMENT naming the value: no inputs, units not a positive multiple of
 * DENSE_UNITS_STEP or of the running target's lanes, weights or bias of another size, inputs that are not
 * whole rows, or outputs of another size.
 */
Result dense_forward (const DenseLayer& layer, std::span<const float> in, std::span<float> out) noexcept;

/// The Highway target dense_forward runs on, and the targets it was compiled for that the CPU runs, so a
/// test runs each (hwy::SetSupportedTargetsForTest).
const char* dense_forward_target () noexcept;
std::vector<std::int64_t> dense_forward_targets ();

} // namespace SIMD
} // namespace Iris

#endif /* IrisSlideSIMDDense_hpp */
