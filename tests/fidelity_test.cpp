// RTM Encode_25
// EncoderQualityLog_32.15: the scores an encode's log reports, PSNR and SSIM of RGB8 tiles against
// their source, checked against values worked by hand from their definitions.
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "IrisSlideFidelity.hpp"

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

TEST_CASE("SSIM of two flat tiles is (2ab + C1) / (a^2 + b^2 + C1), and 1 for a tile equal to its source", "[Encode_25]")
{
    // A flat window has no variance and no covariance, so the contrast-structure term is C2 / C2.
    const double a = 120.0, b = 100.0, c1 = (0.01 * 255.0) * (0.01 * 255.0);
    const Fidelity::Score flat = Fidelity::score(filled(120), filled(100), LENGTH);
    constexpr std::uint64_t windows_a_side = LENGTH - Fidelity::SSIM_WINDOW + 1;
    CHECK(flat.ssim_windows == windows_a_side * windows_a_side * 3);
    CHECK(Fidelity::ssim(flat) == Catch::Approx((2 * a * b + c1) / (a * a + b * b + c1)).epsilon(1e-9));
    std::vector<std::uint8_t> texture(std::size_t{LENGTH} * LENGTH * 3);
    for (std::size_t at = 0; at < texture.size(); ++at) texture[at] = static_cast<std::uint8_t>((at * 37) % 251);
    CHECK(Fidelity::ssim(Fidelity::score(texture, texture, LENGTH)) == Catch::Approx(1.0).epsilon(1e-12));
}

TEST_CASE("Scores of tiles add, so a layer's PSNR and SSIM are over every tile's values and windows", "[Encode_25]")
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
