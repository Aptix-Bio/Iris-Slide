// Copyright (c) 2026 Aptix Bio
//
// RTM Encode_25
// EncoderQualityLog_32.15, ScoreOnce_45.5: the scores an encode's log reports, PSNR of RGB8 tiles against their
// source, and SSIM when the encode asks for it, computed by ONNX Runtime's SSIM graph, checked against values worked
// by hand from their definitions and against SSIM's definition computed here in double precision.
#include <algorithm>
#include <array>
#include <span>
#include <cmath>
#include <cstdint>
#include <limits>
#include <random>
#include <stdexcept>
#include <vector>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "IrisSlideFidelity.hpp"
#if IRIS_SLIDE_ONNX_RUNTIME
#include "IrisSlideOnnx.hpp"
#endif

namespace Fidelity = IrisSlide::Fidelity;

namespace {
constexpr std::uint32_t LENGTH = 32;   // a stub tile, wider than the SSIM window
std::vector<std::uint8_t> filled(std::uint8_t value) { return std::vector<std::uint8_t>(std::size_t{LENGTH} * LENGTH * 3, value); }
} // namespace

TEST_CASE("PSNR is 10 log10(255^2 / MSE) over every value, and infinite for a tile equal to its source", "[Encode_25]")
{
    const Fidelity::Score off_by_one = Fidelity::score(filled(101), filled(100), LENGTH);
    CHECK(off_by_one.values == std::uint64_t{LENGTH} * LENGTH * 3);
    CHECK(Fidelity::psnr(off_by_one) == Catch::Approx(10.0 * std::log10(255.0 * 255.0)).epsilon(1e-12));
    CHECK(Fidelity::psnr(Fidelity::score(filled(100), filled(100), LENGTH)) == std::numeric_limits<double>::infinity());
}

TEST_CASE("Scores of tiles add, so a layer's PSNR is over every tile's values", "[Encode_25]")
{
    Fidelity::Score total;
    Fidelity::add(total, Fidelity::score(filled(101), filled(100), LENGTH));
    Fidelity::add(total, Fidelity::score(filled(100), filled(100), LENGTH));
    // Half the values off by one: MSE 0.5.
    CHECK(Fidelity::psnr(total) == Catch::Approx(10.0 * std::log10(255.0 * 255.0 / 0.5)).epsilon(1e-12));
}

TEST_CASE("A tile whose size is not its length's RGB8 is refused by name", "[Encode_25]")
{
    CHECK_THROWS_AS(Fidelity::score(filled(1), std::vector<std::uint8_t>(5), LENGTH), std::invalid_argument);
}

#if IRIS_SLIDE_ONNX_RUNTIME
namespace {
/// One window's weighted moments: the two means, the two second moments and the cross moment.
struct WindowMoments {
    double mx = 0, my = 0, sxx = 0, syy = 0, sxy = 0;
};
/// The moments of the SSIM window at (@p row, @p column) of @p channel, weighted by the window's weights @p w.
WindowMoments window_moments(const std::vector<std::uint8_t>& image, const std::vector<std::uint8_t>& source, std::uint32_t length,
                             std::uint32_t channel, std::uint32_t row, std::uint32_t column,
                             const std::array<double, Fidelity::SSIM_WINDOW>& w)
{
    WindowMoments m;
    for (std::uint32_t r = 0; r < Fidelity::SSIM_WINDOW; ++r)
        for (std::uint32_t c = 0; c < Fidelity::SSIM_WINDOW; ++c) {
            const std::size_t at = ((std::size_t{row} + r) * length + column + c) * 3 + channel;
            const double weight = w[r] * w[c], x = image[at], y = source[at];
            m.mx += weight * x;
            m.my += weight * y;
            m.sxx += weight * x * x;
            m.syy += weight * y * y;
            m.sxy += weight * x * y;
        }
    return m;
}

/// SSIM's definition (IrisSlideFidelity.hpp) in double precision, summed over every window of every channel of
/// one tile: the oracle the SSIM graph is held to, the library's own SSIM until ScoreOnce_45.5.
double ssim_sum_oracle(const std::vector<std::uint8_t>& image, const std::vector<std::uint8_t>& source, std::uint32_t length)
{
    const std::array<double, Fidelity::SSIM_WINDOW> w = Fidelity::ssim_window();
    const double c1 = (Fidelity::SSIM_K1 * Fidelity::PEAK) * (Fidelity::SSIM_K1 * Fidelity::PEAK);
    const double c2 = (Fidelity::SSIM_K2 * Fidelity::PEAK) * (Fidelity::SSIM_K2 * Fidelity::PEAK);
    const std::uint32_t across = length - Fidelity::SSIM_WINDOW + 1;
    double total = 0.0;
    for (std::uint32_t channel = 0; channel < 3; ++channel)
        for (std::uint32_t row = 0; row < across; ++row)
            for (std::uint32_t column = 0; column < across; ++column) {
                const WindowMoments m = window_moments(image, source, length, channel, row, column, w);
                const double vx = m.sxx - m.mx * m.mx, vy = m.syy - m.my * m.my, cov = m.sxy - m.mx * m.my;
                total += ((2 * m.mx * m.my + c1) * (2 * cov + c2)) / ((m.mx * m.mx + m.my * m.my + c1) * (vx + vy + c2));
            }
    return total;
}
/// A tile of tissue-like texture, its noise from @p seed.
std::vector<std::uint8_t> textured(std::uint32_t seed)
{
    std::mt19937 random(seed);
    std::uniform_int_distribution<int> noise(-40, 40);
    std::vector<std::uint8_t> tile(std::size_t{LENGTH} * LENGTH * 3);
    for (std::size_t at = 0; at < tile.size(); ++at)
        tile[at] = static_cast<std::uint8_t>(std::clamp(120 + int((at / 3) % LENGTH) * 2 + noise(random), 0, 255));
    return tile;
}
} // namespace

TEST_CASE("The SSIM graph gives SSIM's definition: flat tiles (2ab + C1) / (a^2 + b^2 + C1), a tile equal to its source 1",
          "[Encode_25]")
{
    const IrisSlide::OnnxSsim ssim(LENGTH);
    constexpr std::uint64_t windows_a_side = LENGTH - Fidelity::SSIM_WINDOW + 1;
    CHECK(ssim.windows() == windows_a_side * windows_a_side * 3);
    // A flat window has no variance and no covariance, so the contrast-structure term is C2 / C2. The graph's float32
    // lies within SSIM_AGREEMENT of the definition, as for any tile (ONNX Runtime's x64 kernels, 2.0e-6 on a flat tile).
    const double a = 120.0, b = 100.0, c1 = (0.01 * 255.0) * (0.01 * 255.0);
    std::array<double, 1> sum {};
    ssim.sums(filled(120), filled(100), sum);
    CHECK(sum[0] / double(ssim.windows()) == Catch::Approx((2 * a * b + c1) / (a * a + b * b + c1)).margin(Fidelity::SSIM_AGREEMENT));
    const std::vector<std::uint8_t> texture = textured(1);
    ssim.sums(texture, texture, sum);
    CHECK(sum[0] / double(ssim.windows()) == Catch::Approx(1.0).margin(Fidelity::SSIM_AGREEMENT));
}

TEST_CASE("The SSIM graph agrees with SSIM's definition in double precision within SSIM_AGREEMENT, each tile of a batch as alone",
          "[Encode_25]")
{
    const IrisSlide::OnnxSsim ssim(LENGTH);
    std::vector<std::uint8_t> images, sources;
    std::vector<double> oracle;
    for (std::uint32_t tile = 0; tile < 3; ++tile) {
        const std::vector<std::uint8_t> image = textured(10 + tile), source = textured(20 + tile);
        images.insert(images.end(), image.begin(), image.end());
        sources.insert(sources.end(), source.begin(), source.end());
        oracle.push_back(ssim_sum_oracle(image, source, LENGTH) / double(ssim.windows()));
    }
    std::vector<double> sums(3);
    ssim.sums(images, sources, sums);
    for (std::size_t tile = 0; tile < 3; ++tile) {
        INFO("tile " << tile << ": the graph " << sums[tile] / double(ssim.windows()) << ", the definition " << oracle[tile]);
        CHECK(std::abs(sums[tile] / double(ssim.windows()) - oracle[tile]) <= Fidelity::SSIM_AGREEMENT);
        std::array<double, 1> alone {};
        const std::size_t bytes = std::size_t{LENGTH} * LENGTH * 3;
        ssim.sums(std::span(images).subspan(tile * bytes, bytes), std::span(sources).subspan(tile * bytes, bytes), alone);
        CHECK(alone[0] == sums[tile]);
    }
}

TEST_CASE("The SSIM graph refuses spans that are not whole tiles, as many sources, one sum a tile, by name", "[Encode_25]")
{
    const IrisSlide::OnnxSsim ssim(LENGTH);
    std::array<double, 1> sum {};
    CHECK_THROWS_AS(ssim.sums(filled(1), std::vector<std::uint8_t>(5), sum), std::runtime_error);
    std::array<double, 2> two {};
    CHECK_THROWS_AS(ssim.sums(filled(1), filled(1), two), std::runtime_error);
    CHECK_THROWS_AS(IrisSlide::OnnxSsim(Fidelity::SSIM_WINDOW - 1), std::runtime_error);
}
#endif
