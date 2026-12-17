// Copyright (c) 2026 Aptix Bio
//
/**
 * @file IrisSlideFidelity.hpp
 * @brief The scores an encode's log reports: PSNR of a layer's tiles against the source, and their SSIM when
 * the encode asks for it (EncoderQualityLog_32.15, ScoreOnce_45.5).
 *
 * RTM Encode_25
 *
 * A tile is scored as RGB8 against its source's RGB8. PSNR is 10 log10(255^2 / MSE), the squared
 * error summed over every value of every tile scored. SSIM is Wang, Bovik, Sheikh and Simoncelli's
 * (IEEE Transactions on Image Processing 13(4), 2004, equation 13 with section III.C's window): an
 * 11 x 11 Gaussian window of sigma 1.5, normalized to sum 1, C1 = (0.01 x 255)^2 and C2 = (0.03 x
 * 255)^2, over every window lying wholly inside a tile, each RGB channel apart; the score is the
 * mean over every window of every channel of every tile. A Score sums a tile's terms, so a layer's
 * scores are its tiles' added in a fixed order, the same for any worker count. The squared error is summed
 * here; SSIM's windows are computed by ONNX Runtime (OnnxSsim, IrisSlideOnnx.hpp), since an encode scores
 * it only when asked, for its speed (decided 2026-12-11).
 *
 * The Iris Slide Encoder is licensed under the MIT software license.
 */
#ifndef IrisSlideFidelity_hpp
#define IrisSlideFidelity_hpp
#include <array>
#include <cmath>
#include <cstdint>
#include <span>
#include <vector>

namespace IrisSlide::Fidelity {

constexpr std::uint32_t SSIM_WINDOW = 11;      ///< the Gaussian window's edge in pixels
constexpr double        SSIM_SIGMA  = 1.5;     ///< its standard deviation in pixels
constexpr double        SSIM_K1     = 0.01;
constexpr double        SSIM_K2     = 0.03;
constexpr double        PEAK        = 255.0;   ///< the dynamic range of an 8-bit value
/// How far SSIM computed in float32 (ONNX Runtime's SSIM graph, ScoreOnce_45.5) may lie from its definition in
/// double precision, a tile's mean over its windows.
constexpr double        SSIM_AGREEMENT = 1e-5;

/// One or more tiles' error terms: the squared error over `values` values, and the SSIM summed over
/// `ssim_windows` windows.
struct Score {
    double        squared_error = 0.0;
    std::uint64_t values        = 0;
    double        ssim_sum      = 0.0;
    std::uint64_t ssim_windows  = 0;
};

/// The squared error of @p image against @p source, each `length` x `length` RGB8 in row order, its SSIM
/// terms left at zero. Throws std::invalid_argument naming the sizes for a span of another size.
Score score (std::span<const std::uint8_t> image, std::span<const std::uint8_t> source, std::uint32_t length);

/// @p part's terms added to @p total.
void add (Score& total, const Score& part) noexcept;

/// PSNR in dB of @p total's values: infinite with no error, 0 with no values.
double psnr (const Score& total) noexcept;

/// The mean SSIM of @p total's windows; 0 with none.
double ssim (const Score& total) noexcept;

/// SSIM's window: a Gaussian of SSIM_SIGMA sampled at its SSIM_WINDOW pixels and normalized to sum 1. Inline, since the
/// library's SSIM graph (IrisSlideOnnx.cpp) reads it and the encoder's scoring is not linked there.
inline std::array<double, SSIM_WINDOW> ssim_window () noexcept
{
    std::array<double, SSIM_WINDOW> weights {};
    double sum = 0.0;
    constexpr double center = (SSIM_WINDOW - 1) / 2.0;
    for (std::uint32_t at = 0; at < SSIM_WINDOW; ++at) {
        const double offset = at - center;
        weights[at] = std::exp(-(offset * offset) / (2.0 * SSIM_SIGMA * SSIM_SIGMA));
        sum += weights[at];
    }
    for (double& weight : weights) weight /= sum;
    return weights;
}


/// What the SSIM graph's values are less as they enter it, so its float32 moments keep their precision: a variance is a
/// difference of two moments, and values about 0 make them small. The graph adds it back to the means.
constexpr float SSIM_SHIFT = 128.0F;


} // namespace IrisSlide::Fidelity
#endif /* IrisSlideFidelity_hpp */
