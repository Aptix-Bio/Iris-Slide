// Copyright (c) 2026 Aptix Bio
//
//
//  IrisSlideAv1Decode.hpp
//  Iris
//
//  AV1 tiles decoded (ARCHITECTURE D9, D22, D28): one focal plane of a tile's bare AV1 stream, by
//  dav1d on the calling thread, as RGB in integer arithmetic, so a stream gives the same bytes on
//  every build and CPU.
//
#ifndef IrisSlideAv1Decode_hpp
#define IrisSlideAv1Decode_hpp
#include <algorithm>
#include <array>
#include <cstdint>
#include <span>

#include "IrisSlideGeometry.hpp"
#include "IrisTypes.hpp"

namespace IrisSlide {
// RTM Decode_09
/// The focal plane shown of a tile of @p planes when the caller names none: the middle one, since a
/// scanner centers its stack on the focus it found *(inference)*. The one place that chooses it, so
/// a better choice (the plane measured sharpest) changes no caller (decided 2026-11-28).
constexpr std::uint16_t shown_plane (std::uint16_t planes) noexcept { return planes / 2; }

/// Focal plane @p plane (Z order, the stream's frame order) of the AV1 tile @p stream, whose tile
/// length is @p length, written to @p pixels as length x length pixels of @p format. The frames before it are decoded, since they
/// predict it, and those after it are not. Each chroma sample covers its 2 × 2 pixels. Throws
/// std::runtime_error naming the value for an empty stream, one dav1d refuses, a frame that is not
/// @p length square, 8-bit 4:2:0 and BT.601 at full range (D22), fewer frames than @p plane needs,
/// a format that is not one of the four 8-bit layouts, or @p pixels too small.
void decode_av1_tile (std::span<const std::uint8_t> stream, std::uint16_t plane, std::uint32_t length, Iris::Format format,
                      std::span<std::uint8_t> pixels);

/// RTM Encode_45: a tile's NV12 (its luma plane, then blue and red difference interleaved, 8-bit 4:2:0 and BT.601 at full
/// range, as the vulkan tier reconstructs it) written to @p pixels as length x length pixels of @p format, by the same
/// conversion as decode_av1_tile's, so the pixels equal its decode of the stream whose reconstruction it is. Throws
/// std::runtime_error naming an odd length, NV12 of another size, a format that is not an 8-bit RGB or RGBA layout, or
/// @p pixels too small.
void nv12_to_pixels (std::span<const std::uint8_t> nv12, std::uint32_t length, Iris::Format format, std::span<std::uint8_t> pixels);

/// One pixel's R, G and B from 8-bit Y, Cb and Cr by ITU-T T.871 (BT.601 at full range), the exact
/// formula rounded half up and clamped, the same on every build and CPU.
constexpr std::array<std::uint8_t, RGB_BYTES> rgb_of_ycbcr (std::uint8_t y, std::uint8_t cb, std::uint8_t cr) noexcept;

// ------------------------------------------------------------------------------------------------
namespace detail {
// rgb_of_ycbcr in fixed point, from BT.601's luma weights
// 0.299, 0.587 and 0.114 as exact ratios. The result equals the exact formula rounded half up for
// every 8-bit (Y, Cb, Cr) (all 2^24 checked, av1_decode_test.cpp): TIE_BIAS is above the error the
// rounded coefficients can add (128 for green's two) and below the distance of the nearest value
// that is not a tie (2^30 / 587000 = 1829), so an exact half rounds up whichever way they erred.
constexpr int FRACTION_BITS = 30;
constexpr std::int64_t ONE = std::int64_t{1} << FRACTION_BITS, TIE_BIAS = 512, HALF_UP = ONE / 2 + TIE_BIAS;
constexpr std::int64_t CHROMA_ZERO = 128, MAX_VALUE = 255;
constexpr std::int64_t fixed (std::int64_t numerator, std::int64_t denominator) noexcept
{
    return (2 * numerator * ONE + denominator) / (2 * denominator);
}
constexpr std::int64_t CR_TO_R = fixed(701, 500), CB_TO_B = fixed(443, 250);                 // 2 (1 - 0.299), 2 (1 - 0.114)
constexpr std::int64_t CB_TO_G = fixed(25251, 73375), CR_TO_G = fixed(209599, 293500);       // each times its weight over 0.587
constexpr std::uint8_t clamped (std::int64_t v) noexcept { return static_cast<std::uint8_t>(std::clamp<std::int64_t>(v, 0, MAX_VALUE)); }
} // namespace detail

constexpr std::array<std::uint8_t, RGB_BYTES> rgb_of_ycbcr (std::uint8_t y, std::uint8_t cb8, std::uint8_t cr8) noexcept
{
    using namespace detail;
    const std::int64_t cb = cb8 - CHROMA_ZERO, cr = cr8 - CHROMA_ZERO;
    // C++20 defines >> of a negative value as an arithmetic shift: every compiler rounds alike.
    return {clamped(y + ((CR_TO_R * cr + HALF_UP) >> FRACTION_BITS)),
            clamped(y + ((HALF_UP - CB_TO_G * cb - CR_TO_G * cr) >> FRACTION_BITS)),
            clamped(y + ((CB_TO_B * cb + HALF_UP) >> FRACTION_BITS))};
}
} // namespace IrisSlide
#endif /* IrisSlideAv1Decode_hpp */
