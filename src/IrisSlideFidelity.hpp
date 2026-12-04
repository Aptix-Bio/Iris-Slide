/**
 * @file IrisSlideFidelity.hpp
 * @brief The scores an encode's log reports: PSNR and SSIM of a layer's tiles against the source
 * (EncoderQualityLog_32.15).
 *
 * RTM Encode_25
 *
 * A tile is scored as RGB8 against its source's RGB8. PSNR is 10 log10(255^2 / MSE), the squared
 * error summed over every value of every tile scored. SSIM is Wang, Bovik, Sheikh and Simoncelli's
 * (IEEE Transactions on Image Processing 13(4), 2004, equation 13 with section III.C's window): an
 * 11 x 11 Gaussian window of sigma 1.5, normalised to sum 1, C1 = (0.01 x 255)^2 and C2 = (0.03 x
 * 255)^2, over every window lying wholly inside a tile, each RGB channel apart; the score is the
 * mean over every window of every channel of every tile. A Score sums a tile's terms, so a layer's
 * scores are its tiles' added in a fixed order, the same for any worker count.
 *
 * The Iris Slide Encoder is licensed under the MIT software license.
 */
#ifndef IrisSlideFidelity_hpp
#define IrisSlideFidelity_hpp
#include <cstdint>
#include <span>

namespace IrisSlide::Fidelity {

constexpr std::uint32_t SSIM_WINDOW = 11;      ///< the Gaussian window's edge in pixels
constexpr double        SSIM_SIGMA  = 1.5;     ///< its standard deviation in pixels
constexpr double        SSIM_K1     = 0.01;
constexpr double        SSIM_K2     = 0.03;
constexpr double        PEAK        = 255.0;   ///< the dynamic range of an 8-bit value

/// One or more tiles' error terms: the squared error over `values` values, and the SSIM summed over
/// `ssim_windows` windows.
struct Score {
    double        squared_error = 0.0;
    std::uint64_t values        = 0;
    double        ssim_sum      = 0.0;
    std::uint64_t ssim_windows  = 0;
};

/// The terms of @p image against @p source, each `length` x `length` RGB8 in row order. Throws
/// std::invalid_argument naming the sizes for a span of another size or a length below SSIM_WINDOW.
Score score (std::span<const std::uint8_t> image, std::span<const std::uint8_t> source, std::uint32_t length);

/// @p part's terms added to @p total.
void add (Score& total, const Score& part) noexcept;

/// PSNR in dB of @p total's values: infinite with no error, 0 with no values.
double psnr (const Score& total) noexcept;

/// The mean SSIM of @p total's windows; 0 with none.
double ssim (const Score& total) noexcept;

} // namespace IrisSlide::Fidelity
#endif /* IrisSlideFidelity_hpp */
