/**
 * @file IrisSlideFidelity.cpp
 * @brief PSNR of a layer's tiles against the source, and SSIM's window (EncoderQualityLog_32.15, ScoreOnce_45.5).
 *
 * RTM Encode_25
 *
 * The Iris Slide Encoder is licensed under the MIT software license.
 */
#include "IrisSlideFidelity.hpp"
#include "IrisSlideGeometry.hpp"   // RGB_BYTES

#include <array>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>

namespace IrisSlide::Fidelity {
/// @p part's terms added to @p total.
void add (Score& total, const Score& part) noexcept;

/// PSNR in dB of @p total's values: infinite with no error, 0 with no values.
double psnr (const Score& total) noexcept;

/// The mean SSIM of @p total's windows; 0 with none.
double ssim (const Score& total) noexcept;

Score score (std::span<const std::uint8_t> image, std::span<const std::uint8_t> source, std::uint32_t length)
{
    const std::size_t bytes = std::size_t{length} * length * RGB_BYTES;
    if (image.size() != bytes || source.size() != bytes)
        throw std::invalid_argument("a tile of " + std::to_string(image.size()) + " bytes scored against a source of " +
                                    std::to_string(source.size()) + "; length " + std::to_string(length) + " is " +
                                    std::to_string(bytes) + " bytes of RGB8");
    // Integer squares summed exactly: a tile's sum is below 2^53, so its double is exact too.
    std::uint64_t squared = 0;
    for (std::size_t at = 0; at < bytes; ++at) {
        const int error = int{image[at]} - int{source[at]};
        squared += static_cast<std::uint64_t>(error * error);
    }
    return {.squared_error = static_cast<double>(squared), .values = bytes};
}

void add (Score& total, const Score& part) noexcept
{
    total.squared_error += part.squared_error;
    total.values += part.values;
    total.ssim_sum += part.ssim_sum;
    total.ssim_windows += part.ssim_windows;
}

double psnr (const Score& total) noexcept
{
    if (total.values == 0) return 0.0;
    if (total.squared_error == 0.0) return std::numeric_limits<double>::infinity();
    return 10.0 * std::log10(PEAK * PEAK / (total.squared_error / double(total.values)));
}

double ssim (const Score& total) noexcept
{
    return total.ssim_windows == 0 ? 0.0 : total.ssim_sum / double(total.ssim_windows);
}

} // namespace IrisSlide::Fidelity
