// RTM Encode_23
// CodebookFit_32.9: the slide's VQ codebook, fitted by Lloyd iterations to a residual with its
// entries' bits, entry 0 the zero correction, its table the final counts, the same bits on every
// platform; and each cell's choice under that table. The residuals are made in the test: cells
// drawn around four fixed corrections, five in eight near zero, as on a slide most cells need none.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include "IrisSlideCodebook.hpp"
#include "IrisSlideNetwork.hpp"

namespace C = IrisSlide::Codebook;

namespace {
constexpr std::uint32_t CELLS = 4096;
/// The correction cluster k's cells sit around: 0 for k = 0, otherwise a pattern of its own.
float centre(std::uint32_t k, std::uint32_t v) { return k == 0 ? 0.0F : static_cast<float>(int((k * 7 + v * 3) % 23) - 11) * static_cast<float>(k); }

/// The cluster cell @p cell is drawn around: 0 for five cells in eight, else 1, 2 or 3.
std::uint32_t cluster_of(std::uint32_t cell) { return cell % 8 < 5 ? 0 : cell % 8 - 4; }
/// Cells drawn around the four centres, with a small deterministic jitter.
std::vector<float> residuals()
{
    std::vector<float> r(std::size_t{CELLS} * C::VALUES);
    for (std::uint32_t cell = 0; cell < CELLS; ++cell)
        for (std::uint32_t v = 0; v < C::VALUES; ++v) {
            const float jitter = static_cast<float>(int((cell * 31 + v * 17) % 7) - 3) * 0.25F;
            r[std::size_t{cell} * C::VALUES + v] = centre(cluster_of(cell), v) + jitter;
        }
    return r;
}

std::uint64_t fnv1a(std::span<const std::uint8_t> bytes)
{
    std::uint64_t hash = 0xCBF29CE484222325ULL;
    for (const std::uint8_t byte : bytes) hash = (hash ^ byte) * 0x100000001B3ULL;
    return hash;
}
} // namespace

TEST_CASE("The codebook finds the corrections the cells sit around, entry 0 at zero, its table their counts", "[Encode_23]")
{
    const auto r = residuals();
    const C::Fitted fitted = C::fit(r, 4, 1.0);
    REQUIRE(fitted.entries == 4);
    REQUIRE(fitted.values.size() == std::size_t{4} * C::VALUES);
    for (std::uint32_t v = 0; v < C::VALUES; ++v) CHECK(fitted.values[v] == 0);   // entry 0 is the zero correction
    // Each non-zero centre is some entry, to within the jitter's mean and fp16's rounding.
    for (std::uint32_t k = 1; k < 4; ++k) {
        bool found = false;
        for (std::uint32_t e = 1; e < 4 && !found; ++e) {
            bool close = true;
            for (std::uint32_t v = 0; v < C::VALUES; ++v)
                close = close && std::abs(fitted.applied[std::size_t{e} * C::VALUES + v] - centre(k, v)) < 0.5;
            found = close;
        }
        INFO("centre " << k);
        CHECK(found);
    }
    // The table sums to 2^precision, and each entry's bits are its share's.
    std::uint32_t total = 0;
    for (const std::uint16_t f : fitted.frequencies) total += f;
    CHECK(total == (1U << fitted.precision));
    for (std::uint32_t e = 0; e < 4; ++e)
        CHECK_THAT(fitted.bits[e], Catch::Matchers::WithinAbs(std::log2(double(1U << fitted.precision) / fitted.frequencies[e]), 1e-9));
    // The cells choose the entry of their own cluster.
    std::vector<std::uint16_t> indices(CELLS);
    const std::size_t corrected = C::choose(fitted, r, 1.0, indices);
    CHECK(corrected > 0);
    CHECK(corrected == static_cast<std::size_t>(std::ranges::count_if(indices, [](std::uint16_t i) { return i != 0; })));
    for (std::uint32_t cell = 8; cell < 16; ++cell) CHECK(indices[cell] == indices[cell - 8]);
    CHECK(indices[0] == 0);
}

TEST_CASE("At a rate too dear to pay, every cell keeps entry 0 and the tile stores no stream", "[Encode_23]")
{
    const auto r = residuals();
    const C::Fitted fitted = C::fit(r, 4, 1.0);
    std::vector<std::uint16_t> indices(CELLS, 9);
    CHECK(C::choose(fitted, r, 1e9, indices) == 0);
    CHECK(std::ranges::all_of(indices, [](std::uint16_t i) { return i == 0; }));
}

TEST_CASE("The codebook fits to the same bits on every platform", "[Encode_23]")
{
    // Pinned from the first macOS arm64 run (Apple clang 21, 2026-12-02); every other cell has to
    // reproduce it, which only fixed-order arithmetic without fused multiply-add and the codebook's
    // own log2 do.
    const C::Fitted fitted = C::fit(residuals(), 16, 30.0, 5);
    std::vector<std::uint8_t> bytes(fitted.values.size() * 2 + fitted.frequencies.size() * 2);
    std::memcpy(bytes.data(), fitted.values.data(), fitted.values.size() * 2);
    std::memcpy(bytes.data() + fitted.values.size() * 2, fitted.frequencies.data(), fitted.frequencies.size() * 2);
    INFO("FNV-1a of the values and the table: 0x" << std::hex << fnv1a(bytes));
    CHECK(fnv1a(bytes) == 0x1FD5EFF6BA0465D3ULL);
}

TEST_CASE("log2 is the platform's to within 1e-12, by plain arithmetic", "[Encode_23]")
{
    for (const double x : {1e-9, 0.001, 0.5, 1.0, 1.5, 2.0, 3.0, 4096.0, 65536.0, 1e12})
        CHECK_THAT(C::log2_of(x), Catch::Matchers::WithinAbs(std::log2(x), 1e-12));
}

TEST_CASE("A codebook the coder cannot code is refused by name", "[Encode_23]")
{
    const auto r = residuals();
    CHECK_THROWS_WITH(C::fit(r, 1, 1.0), Catch::Matchers::ContainsSubstring("a codebook of 1 entries"));
    CHECK_THROWS_WITH(C::fit(std::span(r).first(47), 4, 1.0), Catch::Matchers::ContainsSubstring("47 values"));
    CHECK_THROWS_WITH(C::fit(r, 4, -1.0), Catch::Matchers::ContainsSubstring("a lambda of -1"));
}
