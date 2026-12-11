//
//  IrisSlideSIMDDense.cpp
//  Iris
//
//  RTM Encode_29 (InferenceBatched_45.2): Iris::SIMD's dense layer, one Highway kernel compiled for
//  every attainable target (foreach_target.h) and chosen at run time (HWY_DYNAMIC_DISPATCH). A vector
//  holds consecutive units of one row, and four rows share each weight vector loaded, so each lane's
//  sum is one unit's sum in the scalar loop's order (IrisSlideSIMDDense.hpp, ARCHITECTURE D40).
//
#ifndef HWY_COMPILE_ALL_ATTAINABLE
#define HWY_COMPILE_ALL_ATTAINABLE
#endif
#undef HWY_TARGET_INCLUDE
#define HWY_TARGET_INCLUDE "IrisSlideSIMDDense.cpp"
#include <hwy/foreach_target.h>   // must come before highway.h
#include <hwy/highway.h>

#include <cstddef>
#include <string>

#include "IrisSlideSIMDDense.hpp"

HWY_BEFORE_NAMESPACE();
namespace Iris::SIMD {
namespace HWY_NAMESPACE {
namespace {
namespace hn = hwy::HWY_NAMESPACE;

/// At most DENSE_UNITS_STEP lanes, so a layer's units fill whole vectors on every target.
using Lanes = hn::CappedTag<float, DENSE_UNITS_STEP>;
/// Rows that share each weight vector loaded.
constexpr std::size_t ROW_BLOCK = 4;

/// ReLU as the scalar loop takes it, std::max(sum, 0.0F): 0 where the sum is below 0, the sum itself
/// otherwise, so a -0 or a NaN is kept as std::max keeps it.
HWY_INLINE hn::VFromD<Lanes> relu (Lanes d, hn::VFromD<Lanes> sum)
{
    const auto zero = hn::Zero(d);
    return hn::IfThenElse(hn::Lt(sum, zero), zero, sum);
}

/// ROW_BLOCK rows of @p layer from @p in into @p out.
HWY_INLINE void rows_block (const DenseLayer& layer, const float* HWY_RESTRICT in, float* HWY_RESTRICT out)
{
    const Lanes d;
    const std::size_t lanes = hn::Lanes(d), inputs = layer.inputs, units = layer.units;
    const float* HWY_RESTRICT w = layer.weights.data();
    const float* in0 = in;
    const float* in1 = in + inputs;
    const float* in2 = in + 2 * inputs;
    const float* in3 = in + 3 * inputs;
    for (std::size_t u = 0; u < units; u += lanes) {
        auto s0 = hn::LoadU(d, layer.bias.data() + u);
        auto s1 = s0, s2 = s0, s3 = s0;
        for (std::size_t i = 0; i < inputs; ++i) {
            const auto weight = hn::LoadU(d, w + i * units + u);
            s0 = hn::Add(s0, hn::Mul(hn::Set(d, in0[i]), weight));
            s1 = hn::Add(s1, hn::Mul(hn::Set(d, in1[i]), weight));
            s2 = hn::Add(s2, hn::Mul(hn::Set(d, in2[i]), weight));
            s3 = hn::Add(s3, hn::Mul(hn::Set(d, in3[i]), weight));
        }
        if (layer.relu) {
            s0 = relu(d, s0);
            s1 = relu(d, s1);
            s2 = relu(d, s2);
            s3 = relu(d, s3);
        }
        hn::StoreU(s0, d, out + u);
        hn::StoreU(s1, d, out + units + u);
        hn::StoreU(s2, d, out + 2 * units + u);
        hn::StoreU(s3, d, out + 3 * units + u);
    }
}

/// One row of @p layer, the same sums as rows_block's.
HWY_INLINE void row_one (const DenseLayer& layer, const float* HWY_RESTRICT in, float* HWY_RESTRICT out)
{
    const Lanes d;
    const std::size_t lanes = hn::Lanes(d), inputs = layer.inputs, units = layer.units;
    const float* HWY_RESTRICT w = layer.weights.data();
    for (std::size_t u = 0; u < units; u += lanes) {
        auto sum = hn::LoadU(d, layer.bias.data() + u);
        for (std::size_t i = 0; i < inputs; ++i) sum = hn::Add(sum, hn::Mul(hn::Set(d, in[i]), hn::LoadU(d, w + i * units + u)));
        if (layer.relu) sum = relu(d, sum);
        hn::StoreU(sum, d, out + u);
    }
}
} // namespace

std::size_t dense_lanes ()
{
    return hn::Lanes(Lanes());
}

const char* dense_target_name ()
{
    return hwy::TargetName(HWY_TARGET);
}

void dense_rows (const DenseLayer& layer, const float* in, std::size_t rows, float* out)
{
    std::size_t row = 0;
    for (; row + ROW_BLOCK <= rows; row += ROW_BLOCK) rows_block(layer, in + row * layer.inputs, out + row * layer.units);
    for (; row < rows; ++row) row_one(layer, in + row * layer.inputs, out + row * layer.units);
}

} // namespace HWY_NAMESPACE
} // namespace Iris::SIMD
HWY_AFTER_NAMESPACE();

#if HWY_ONCE
namespace Iris::SIMD {
HWY_EXPORT(dense_rows);
HWY_EXPORT(dense_lanes);
HWY_EXPORT(dense_target_name);

namespace {
Result refused (const std::string& message) noexcept
{
    return Result::failure(Domain::IRIS_HEADERS, HeadersError::SIMD_INVALID_ARGUMENT, message);
}
} // namespace

// RTM Encode_29
Result dense_forward (const DenseLayer& layer, std::span<const float> in, std::span<float> out) noexcept
{
    if (layer.inputs == 0) return refused("a dense layer of 0 inputs");
    if (layer.units == 0 || layer.units % DENSE_UNITS_STEP != 0)
        return refused("a dense layer of " + std::to_string(layer.units) + " units; a positive multiple of " + std::to_string(DENSE_UNITS_STEP));
    const std::size_t weights = std::size_t{layer.inputs} * layer.units;
    if (layer.weights.size() != weights || layer.bias.size() != layer.units)
        return refused(std::to_string(layer.weights.size()) + " weights and " + std::to_string(layer.bias.size()) + " biases for " +
                       std::to_string(layer.inputs) + " inputs to " + std::to_string(layer.units) + " units; " + std::to_string(weights) +
                       " and " + std::to_string(layer.units));
    const std::size_t lanes = HWY_DYNAMIC_DISPATCH(dense_lanes)();
    if (layer.units % lanes != 0)
        return refused("a dense layer of " + std::to_string(layer.units) + " units on " + HWY_DYNAMIC_DISPATCH(dense_target_name)() +
                       ", whose vectors hold " + std::to_string(lanes) + " lanes");
    if (in.size() % layer.inputs != 0)
        return refused(std::to_string(in.size()) + " inputs are not whole rows of " + std::to_string(layer.inputs));
    const std::size_t rows = in.size() / layer.inputs;
    if (out.size() != rows * layer.units)
        return refused(std::to_string(out.size()) + " outputs for " + std::to_string(rows) + " rows of " + std::to_string(layer.units) + " units");
    HWY_DYNAMIC_DISPATCH(dense_rows)(layer, in.data(), rows, out.data());
    return Result::success();
}

const char* dense_forward_target () noexcept
{
    return HWY_DYNAMIC_DISPATCH(dense_target_name)();
}

std::vector<std::int64_t> dense_forward_targets ()
{
    return hwy::SupportedAndGeneratedTargets();   // this file's targets: every attainable one
}
} // namespace Iris::SIMD
#endif
