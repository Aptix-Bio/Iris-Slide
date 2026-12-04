/**
 * @file IrisSlideFidelity.cpp
 * @brief PSNR and SSIM of a layer's tiles against the source (EncoderQualityLog_32.15).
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
#include <vector>

namespace IrisSlide::Fidelity {
namespace {
constexpr std::size_t CHANNELS = RGB_BYTES;
/// The five local sums SSIM takes from a window: the means of x and y, of x^2 and y^2, and of xy.
constexpr std::size_t MOMENTS = 5;

/// The window's weights: a Gaussian of SSIM_SIGMA sampled at the window's pixels and normalised.
std::array<double, SSIM_WINDOW> gaussian () noexcept
{
    std::array<double, SSIM_WINDOW> weights {};
    double sum = 0.0;
    constexpr double centre = (SSIM_WINDOW - 1) / 2.0;
    for (std::uint32_t at = 0; at < SSIM_WINDOW; ++at) {
        const double offset = at - centre;
        weights[at] = std::exp(-(offset * offset) / (2.0 * SSIM_SIGMA * SSIM_SIGMA));
        sum += weights[at];
    }
    for (double& weight : weights) weight /= sum;
    return weights;
}

/// One channel's five moments at every pixel, `moments[m][row * length + column]`.
using Moments = std::array<std::vector<double>, MOMENTS>;

/// The five moments of channel @p channel, filtered along each row: `rows[m][row * across + column]`
/// for the `across` = length - SSIM_WINDOW + 1 windows a row holds.
Moments filter_rows (std::span<const std::uint8_t> image, std::span<const std::uint8_t> source, std::uint32_t length, std::size_t channel,
                     const std::array<double, SSIM_WINDOW>& weights)
{
    const std::size_t across = length - SSIM_WINDOW + 1;
    Moments rows;
    for (auto& moment : rows) moment.assign(std::size_t{length} * across, 0.0);
    for (std::size_t row = 0; row < length; ++row)
        for (std::size_t column = 0; column < across; ++column) {
            std::array<double, MOMENTS> sum {};
            for (std::size_t tap = 0; tap < SSIM_WINDOW; ++tap) {
                const std::size_t at = (row * length + column + tap) * CHANNELS + channel;
                const double x = image[at], y = source[at], w = weights[tap];
                sum = {sum[0] + w * x, sum[1] + w * y, sum[2] + w * x * x, sum[3] + w * y * y, sum[4] + w * x * y};
            }
            for (std::size_t m = 0; m < MOMENTS; ++m) rows[m][row * across + column] = sum[m];
        }
    return rows;
}

/// The SSIM summed over every window of one channel, from its row-filtered moments.
double channel_ssim (const Moments& rows, std::uint32_t length, const std::array<double, SSIM_WINDOW>& weights) noexcept
{
    const std::size_t across = length - SSIM_WINDOW + 1;
    constexpr double c1 = (SSIM_K1 * PEAK) * (SSIM_K1 * PEAK), c2 = (SSIM_K2 * PEAK) * (SSIM_K2 * PEAK);
    double total = 0.0;
    for (std::size_t row = 0; row < across; ++row)
        for (std::size_t column = 0; column < across; ++column) {
            std::array<double, MOMENTS> m {};
            for (std::size_t tap = 0; tap < SSIM_WINDOW; ++tap) {
                const std::size_t at = (row + tap) * across + column;
                const double w = weights[tap];
                m = {m[0] + w * rows[0][at], m[1] + w * rows[1][at], m[2] + w * rows[2][at], m[3] + w * rows[3][at], m[4] + w * rows[4][at]};
            }
            const double vx = m[2] - m[0] * m[0], vy = m[3] - m[1] * m[1], cov = m[4] - m[0] * m[1];
            total += ((2.0 * m[0] * m[1] + c1) * (2.0 * cov + c2)) / ((m[0] * m[0] + m[1] * m[1] + c1) * (vx + vy + c2));
        }
    return total;
}
} // namespace

Score score (std::span<const std::uint8_t> image, std::span<const std::uint8_t> source, std::uint32_t length)
{
    const std::size_t bytes = std::size_t{length} * length * CHANNELS;
    if (length < SSIM_WINDOW)
        throw std::invalid_argument("a tile of length " + std::to_string(length) + " is smaller than the SSIM window of " +
                                    std::to_string(SSIM_WINDOW));
    if (image.size() != bytes || source.size() != bytes)
        throw std::invalid_argument("a tile of " + std::to_string(image.size()) + " bytes scored against a source of " +
                                    std::to_string(source.size()) + "; length " + std::to_string(length) + " is " +
                                    std::to_string(bytes) + " bytes of RGB8");
    Score result {.values = bytes};
    for (std::size_t at = 0; at < bytes; ++at) {
        const double error = static_cast<double>(image[at]) - static_cast<double>(source[at]);
        result.squared_error += error * error;
    }
    static const std::array<double, SSIM_WINDOW> weights = gaussian();
    for (std::size_t channel = 0; channel < CHANNELS; ++channel)
        result.ssim_sum += channel_ssim(filter_rows(image, source, length, channel, weights), length, weights);
    const std::uint64_t across = length - SSIM_WINDOW + 1;
    result.ssim_windows = across * across * CHANNELS;
    return result;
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
