// Copyright (c) 2026 Aptix Bio
//
//
//  IrisSIMDTensor.cpp
//  Iris
//
//  The cipher's per-tile loops as Highway kernels (TensorSimd_45.21), each compiled for every attainable target
//  (foreach_target.h) and chosen at run time (HWY_DYNAMIC_DISPATCH). A tile row is split into its RGB channels by an
//  interleaved load, each channel into its four column phases by a second, so a row reaches the model's 4 x 4
//  space-to-depth layout in whole vectors; unpacking runs the same two steps back as interleaved stores. A drawn value
//  is computed in double, as Model::drawn_value computes it, a vector of values at a time. A row's few values past the
//  last whole vector take the scalar formula, which the vector one equals.
//
#ifndef HWY_COMPILE_ALL_ATTAINABLE
#define HWY_COMPILE_ALL_ATTAINABLE
#endif
#undef HWY_TARGET_INCLUDE
#define HWY_TARGET_INCLUDE "IrisSIMDTensor.cpp"
#include <hwy/foreach_target.h>   // must come before highway.h
#include <hwy/highway.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <concepts>
#include <vector>

#include "IFE_Bytes.hpp"       // Iris::File::float_to_half and half_to_float, the scalar tails' binary16

#include "IrisSIMDTensor.hpp"
#include "IrisSlideCell.hpp"   // Model::drawn_value, the scalar formula the kernels equal, and the model's constants

#ifndef IRIS_SIMD_TENSOR_ONCE
#define IRIS_SIMD_TENSOR_ONCE
namespace Iris::SIMD::detail {
// The model's own constants, so the kernels' layout follows the model's definition of it.
using IrisSlide::Model::CELL_SIDE;   // a cell's edge, the space-to-depth's factor
using IrisSlide::Model::CHANNELS;    // RGB
constexpr float EIGHT_BIT = static_cast<float>(IrisSlide::Fidelity::PEAK);   // an 8-bit value's range, in float32
/// The tensor's plane for channel @p ch at phase (@p row_phase, @p column_phase) of a cell: (r * 4 + c) * 3 + ch.
constexpr std::size_t plane_of (std::size_t row_phase, std::size_t column_phase, std::size_t ch) noexcept
{
    return (row_phase * CELL_SIDE + column_phase) * CHANNELS + ch;
}
} // namespace Iris::SIMD::detail
#endif

HWY_BEFORE_NAMESPACE();
namespace Iris::SIMD {
namespace HWY_NAMESPACE {
namespace hn = hwy::HWY_NAMESPACE;
using detail::CELL_SIDE;
using detail::CHANNELS;
using detail::plane_of;

/// One tile row @p y of @p tile into the tensor, each value / 255 in float32, handed to @p store(plane offset, cell
/// column, vector of float32 values) for whole vectors and to @p store_one for the columns past them. The contract is a
/// requires-expression, not std::invocable: a scalable target's vector (SVE) is no complete type, which the standard's
/// invocable traits require.
template <class Store, class StoreOne>
    requires requires(Store& store, StoreOne& store_one, std::size_t at, hn::Vec<hn::ScalableTag<float>> values, float value) {
        store(at, at, values);
        store_one(at, at, value);
    }
HWY_INLINE void pack_row (const std::uint8_t* tile, std::size_t length, std::size_t y, std::uint8_t* channels, Store&& store, StoreOne&& store_one)
{
    const hn::ScalableTag<float> df;
    const hn::Rebind<std::uint8_t, decltype(df)> d8;
    const hn::Rebind<std::int32_t, decltype(df)> d32;
    const std::size_t lanes = hn::Lanes(df), cells = length / CELL_SIDE;
    const std::uint8_t* row = tile + y * length * CHANNELS;
    std::uint8_t* red = channels;
    std::uint8_t* green = channels + length;
    std::uint8_t* blue = channels + 2 * length;
    // The row's pixels into its three channel rows.
    std::size_t x = 0;
    for (; x + lanes <= length; x += lanes) {
        hn::Vec<decltype(d8)> r, g, b;
        hn::LoadInterleaved3(d8, row + x * CHANNELS, r, g, b);
        hn::StoreU(r, d8, red + x);
        hn::StoreU(g, d8, green + x);
        hn::StoreU(b, d8, blue + x);
    }
    for (; x < length; ++x) {
        red[x] = row[x * CHANNELS];
        green[x] = row[x * CHANNELS + 1];
        blue[x] = row[x * CHANNELS + 2];
    }
    // Each channel row into its four column phases, a cell column a lane.
    const auto unit = [df, d32](hn::Vec<decltype(d8)> values) { return hn::Div(hn::ConvertTo(df, hn::PromoteTo(d32, values)), hn::Set(df, detail::EIGHT_BIT)); };
    const std::size_t row_phase = y % CELL_SIDE, offset = (y / CELL_SIDE) * cells;
    for (std::size_t ch = 0; ch < CHANNELS; ++ch) {
        const std::uint8_t* channel = channels + ch * length;
        std::size_t i = 0;
        for (; i + lanes <= cells; i += lanes) {
            hn::Vec<decltype(d8)> p0, p1, p2, p3;
            hn::LoadInterleaved4(d8, channel + i * CELL_SIDE, p0, p1, p2, p3);
            store(plane_of(row_phase, 0, ch), offset + i, unit(p0));
            store(plane_of(row_phase, 1, ch), offset + i, unit(p1));
            store(plane_of(row_phase, 2, ch), offset + i, unit(p2));
            store(plane_of(row_phase, 3, ch), offset + i, unit(p3));
        }
        for (; i < cells; ++i)
            for (std::size_t phase = 0; phase < CELL_SIDE; ++phase)
                store_one(plane_of(row_phase, phase, ch), offset + i, static_cast<float>(channel[i * CELL_SIDE + phase]) / detail::EIGHT_BIT);
    }
}

void tile_to_tensor_f16 (const std::uint8_t* tile, std::uint32_t length, std::uint16_t* tensor)
{
    const hn::ScalableTag<float> df;
    const hn::Rebind<hwy::float16_t, decltype(df)> dh;
    const std::size_t plane = std::size_t{length / CELL_SIDE} * (length / CELL_SIDE);
    auto* halves = reinterpret_cast<hwy::float16_t*>(tensor);
    std::vector<std::uint8_t> channels(std::size_t{length} * CHANNELS);
    for (std::size_t y = 0; y < length; ++y)
        pack_row(tile, length, y, channels.data(),
                 [dh, halves, plane](std::size_t p, std::size_t at, hn::Vec<decltype(df)> v) { hn::StoreU(hn::DemoteTo(dh, v), dh, halves + p * plane + at); },
                 [tensor, plane](std::size_t p, std::size_t at, float v) { tensor[p * plane + at] = Iris::File::float_to_half(v); });
}

void tile_to_tensor_f32 (const std::uint8_t* tile, std::uint32_t length, float* tensor)
{
    const hn::ScalableTag<float> df;
    const std::size_t plane = std::size_t{length / CELL_SIDE} * (length / CELL_SIDE);
    std::vector<std::uint8_t> channels(std::size_t{length} * CHANNELS);
    for (std::size_t y = 0; y < length; ++y)
        pack_row(tile, length, y, channels.data(),
                 [df, tensor, plane](std::size_t p, std::size_t at, hn::Vec<decltype(df)> v) { hn::StoreU(v, df, tensor + p * plane + at); },
                 [tensor, plane](std::size_t p, std::size_t at, float v) { tensor[p * plane + at] = v; });
}

/// Channel @p ch of a tile row's cells, its four column phases at @p offset of their planes (`plane` values each, row phase
/// @p row_phase) of @p tensor, into @p channel, `cells` x CELL_SIDE values; whether every value is finite.
HWY_INLINE bool unpack_channel (const std::uint16_t* tensor, std::size_t plane, std::size_t cells, std::size_t row_phase, std::size_t offset,
                                std::size_t ch, float* channel)
{
    const hn::ScalableTag<float> df;
    const hn::Rebind<hwy::float16_t, decltype(df)> dh;
    const hn::Rebind<std::uint16_t, decltype(df)> du;
    // A binary16 with every exponent bit set is infinite or NaN. Its bits are tested, since a target with no conversion
    // instructions (SSE2) promotes those to finite values.
    constexpr std::uint16_t HALF_EXPONENT_BITS = 0x7C00;
    const std::size_t lanes = hn::Lanes(df);
    bool finite = true;
    // The exponent's mask is made in the lambda: a scalable target's vector (SVE) cannot be captured by copy.
    const auto load = [&finite, tensor, plane, row_phase, offset, ch, df, dh, du](std::size_t phase, std::size_t i) {
        const auto exponent = hn::Set(du, HALF_EXPONENT_BITS);
        const auto bits = hn::LoadU(du, tensor + plane_of(row_phase, phase, ch) * plane + offset + i);
        finite = finite && hn::AllFalse(du, hn::Eq(hn::And(bits, exponent), exponent));
        return hn::PromoteTo(df, hn::BitCast(dh, bits));
    };
    std::size_t i = 0;
    for (; i + lanes <= cells; i += lanes) hn::StoreInterleaved4(load(0, i), load(1, i), load(2, i), load(3, i), df, channel + i * CELL_SIDE);
    for (; i < cells; ++i)
        for (std::size_t phase = 0; phase < CELL_SIDE; ++phase) {
            const float v = Iris::File::half_to_float(tensor[plane_of(row_phase, phase, ch) * plane + offset + i]);
            finite = finite && std::isfinite(v);
            channel[i * CELL_SIDE + phase] = v;
        }
    return finite;
}

bool tensor_f16_to_tile (const std::uint16_t* tensor, std::uint32_t length, float* tile)
{
    const hn::ScalableTag<float> df;
    const std::size_t lanes = hn::Lanes(df), cells = length / CELL_SIDE, plane = cells * cells;
    std::vector<float> channels(std::size_t{length} * CHANNELS);
    bool finite = true;
    for (std::size_t y = 0; y < length; ++y) {
        const std::size_t row_phase = y % CELL_SIDE, offset = (y / CELL_SIDE) * cells;
        // The four column phases of each channel into its channel row.
        for (std::size_t ch = 0; ch < CHANNELS; ++ch)
            finite = unpack_channel(tensor, plane, cells, row_phase, offset, ch, channels.data() + ch * length) && finite;
        // The channel rows into the tile's RGB row.
        float* row = tile + y * length * CHANNELS;
        std::size_t x = 0;
        for (; x + lanes <= length; x += lanes)
            hn::StoreInterleaved3(hn::LoadU(df, channels.data() + x), hn::LoadU(df, channels.data() + length + x),
                                  hn::LoadU(df, channels.data() + 2 * length + x), df, row + x * CHANNELS);
        for (; x < length; ++x)
            for (std::size_t ch = 0; ch < CHANNELS; ++ch) row[x * CHANNELS + ch] = channels[ch * length + x];
    }
    return finite;
}

std::uint64_t drawn_values (const std::uint8_t* decoded, const float* corrections, const double* entries, const std::uint8_t* source,
                            std::uint8_t* drawn, std::size_t count)
{
    const hn::ScalableTag<double> dd;
    const hn::Rebind<float, decltype(dd)> df;
    const hn::Rebind<std::int32_t, decltype(dd)> d32;
    const hn::Rebind<std::uint8_t, decltype(dd)> d8;
    const std::size_t lanes = hn::Lanes(dd);
    const auto peak = hn::Set(dd, IrisSlide::Fidelity::PEAK), zero = hn::Zero(dd), one = hn::Set(dd, 1.0), half = hn::Set(dd, 0.5);
    auto squared = hn::Zero(dd);
    std::size_t at = 0;
    for (; at + lanes <= count; at += lanes) {
        // Model::drawn_value: decoded + 255 x correction + entry, clamped to 0..255, rounded half away from zero (std::lround
        // of a value at least 0 is its floor plus one when its fraction is at least a half; the fraction is exact).
        const auto value = hn::PromoteTo(dd, hn::PromoteTo(d32, hn::LoadU(d8, decoded + at)));
        auto x = hn::Add(value, hn::Mul(peak, hn::PromoteTo(dd, hn::LoadU(df, corrections + at))));
        if (entries) x = hn::Add(x, hn::LoadU(dd, entries + at));
        x = hn::Min(hn::Max(x, zero), peak);
        const auto floor = hn::Floor(x);
        const auto rounded = hn::IfThenElse(hn::Ge(hn::Sub(x, floor), half), hn::Add(floor, one), floor);
        if (drawn) hn::StoreU(hn::DemoteTo(d8, hn::DemoteTo(d32, rounded)), d8, drawn + at);
        if (source) {
            const auto error = hn::Sub(rounded, hn::PromoteTo(dd, hn::PromoteTo(d32, hn::LoadU(d8, source + at))));
            squared = hn::Add(squared, hn::Mul(error, error));   // exact: integers below 2^53
        }
    }
    auto total = static_cast<std::uint64_t>(hn::ReduceSum(dd, squared));
    for (; at < count; ++at) {
        const std::uint8_t value = IrisSlide::Model::drawn_value(decoded[at], static_cast<double>(corrections[at]), entries ? entries[at] : 0.0);
        if (drawn) drawn[at] = value;
        if (source) {
            const int error = int{value} - int{source[at]};
            total += static_cast<std::uint64_t>(error * error);
        }
    }
    return source ? total : 0;
}

const char* tensor_target_name ()
{
    return hwy::TargetName(HWY_TARGET);
}
} // namespace HWY_NAMESPACE
} // namespace Iris::SIMD
HWY_AFTER_NAMESPACE();

#if HWY_ONCE
namespace Iris::SIMD {
HWY_EXPORT(tile_to_tensor_f16);
HWY_EXPORT(tile_to_tensor_f32);
HWY_EXPORT(tensor_f16_to_tile);
HWY_EXPORT(drawn_values);
HWY_EXPORT(tensor_target_name);

// RTM Encode_29: the contract's input for one tile.
void tile_to_tensor_f16 (const std::uint8_t* tile, std::uint32_t length, std::uint16_t* tensor) noexcept
{
    HWY_DYNAMIC_DISPATCH(tile_to_tensor_f16)(tile, length, tensor);
}
// RTM Encode_19: the trainer's input for one tile.
void tile_to_tensor_f32 (const std::uint8_t* tile, std::uint32_t length, float* tensor) noexcept
{
    HWY_DYNAMIC_DISPATCH(tile_to_tensor_f32)(tile, length, tensor);
}
// RTM Encode_29: the model's corrections for one tile.
bool tensor_f16_to_tile (const std::uint16_t* tensor, std::uint32_t length, float* tile) noexcept
{
    return HWY_DYNAMIC_DISPATCH(tensor_f16_to_tile)(tensor, length, tile);
}
// RTM Encode_25: a row of drawn values and their squared error.
std::uint64_t drawn_values (const std::uint8_t* decoded, const float* corrections, const double* entries, const std::uint8_t* source,
                            std::uint8_t* drawn, std::size_t count) noexcept
{
    return HWY_DYNAMIC_DISPATCH(drawn_values)(decoded, corrections, entries, source, drawn, count);
}
const char* tensor_target_name () noexcept
{
    return HWY_DYNAMIC_DISPATCH(tensor_target_name)();
}
} // namespace Iris::SIMD
#endif // HWY_ONCE
