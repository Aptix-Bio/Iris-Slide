// RTM Entropy_01, Entropy_02, Entropy_03, Entropy_04, Entropy_05
// IndexStreamCoder_36: the rANS coder of the CIPHER block's per-tile index streams (ARCHITECTURE
// D32): a 32-bit state with 16-bit refills, each lane its own run, block i in lane i mod the lane
// count. The known vectors were written by an independent encoder, in Python, from the stream's
// text alone (the expected bytes below are its output, 2026-12-02), so the C++ coder is checked
// against a second implementation instead of against itself.
#include <array>
#include <cmath>
#include <cstdint>
#include <random>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_exception.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "IrisSlideRans.hpp"

using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::MessageMatches;
using IrisSlide::RansSymbol;
using IrisSlide::RansTable;

namespace {
constexpr std::uint64_t SEED = 20261202;
constexpr std::size_t TILE_BLOCKS = 4096;   // one index a 4x4 block of a 256-pixel tile
using Bytes = std::vector<std::uint8_t>;

/// One known vector: a table, the symbols, and the lane runs the independent encoder wrote.
struct Known {
    const char* what;
    std::uint8_t precision;
    std::vector<std::uint16_t> frequencies;
    std::vector<RansSymbol> symbols;
    std::vector<Bytes> lanes;
};
std::vector<std::uint16_t> repeated (std::uint16_t value, std::size_t count) { return std::vector<std::uint16_t>(count, value); }
std::vector<RansSymbol> run_of (RansSymbol value, std::size_t count) { return std::vector<RansSymbol>(count, value); }
std::vector<RansSymbol> joined (std::vector<RansSymbol> a, const std::vector<RansSymbol>& b)
{
    a.insert(a.end(), b.begin(), b.end());
    return a;
}
std::vector<RansSymbol> counting (std::size_t count)
{
    std::vector<RansSymbol> out(count);
    for (std::size_t i = 0; i < count; ++i) out[i] = RansSymbol(i % 16);
    return out;
}
/// The λ 10 operating point's shape (entry 0 at 4 %), as the independent encoder made its 12-bit row
/// from counts 164, 256 × 15.
const std::vector<std::uint16_t> LAMBDA_10 = {168, 262, 262, 262, 262, 262, 262, 262, 262, 262, 262, 262, 262, 262, 261, 261};

std::vector<Known> known_vectors ()
{
    return {
        {"two symbols at precision 1", 1, {1, 1}, {0, 1, 1, 0, 1, 0, 0, 0}, {{0x16, 0x00, 0x00, 0x01}}},
        {"sixteen uniform symbols at precision 12", 12, repeated(256, 16), counting(16),
         {{0x43, 0x00, 0x01, 0x00, 0x87, 0x21, 0xCB, 0x65, 0x0F, 0xA9, 0x00, 0xED}}},
        {"sixteen uniform symbols at precision 16 in 4 lanes", 16, repeated(4096, 16), counting(32),
         {{0xC8, 0x00, 0x01, 0x00, 0xC8, 0x40, 0x00, 0x40}, {0xD9, 0x11, 0x01, 0x00, 0xD9, 0x50, 0x00, 0x50},
          {0xEA, 0x22, 0x01, 0x00, 0xEA, 0x60, 0x00, 0x60}, {0xFB, 0x33, 0x01, 0x00, 0xFB, 0x70, 0x00, 0x70}}},
        {"a symbol of frequency 1 at precision 16, every step refilling", 16,
         joined({65521}, repeated(1, 15)), joined(run_of(15, 8), run_of(0, 8)),
         {{0xFF, 0xFF, 0x01, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x78, 0x00}}},
        {"the most skewed row at precision 16", 16, {65535, 1}, joined(joined(run_of(0, 20), {1}), run_of(0, 3)),
         {{0x13, 0x00, 0x02, 0x00, 0x01, 0x00}, {0x0C, 0x00, 0x01, 0x00}}},
        {"no symbols in 4 lanes", 12, repeated(256, 16), {},
         {{0x00, 0x00, 0x01, 0x00}, {0x00, 0x00, 0x01, 0x00}, {0x00, 0x00, 0x01, 0x00}, {0x00, 0x00, 0x01, 0x00}}},
        {"five symbols in 4 lanes, a partial last round", 12, LAMBDA_10, {3, 0, 15, 7, 1},
         {{0xE2, 0x52, 0xF4, 0x00}, {0x10, 0x60, 0x18, 0x00}, {0x14, 0xBF, 0x0F, 0x00}, {0xF0, 0xA6, 0x0F, 0x00}}},
    };
}

/// The encoder's lane runs, copied out of its scratch.
std::vector<Bytes> encoded (const RansTable& table, std::span<const RansSymbol> symbols, std::size_t lanes)
{
    Bytes scratch(IrisSlide::rans_scratch_bytes(symbols.size(), lanes));
    std::vector<std::span<const std::uint8_t>> runs(lanes);
    IrisSlide::encode_rans_lanes(table, symbols, scratch, runs);
    std::vector<Bytes> out;
    for (const auto run : runs) out.emplace_back(run.begin(), run.end());
    return out;
}
std::vector<RansSymbol> decoded (const RansTable& table, const std::vector<Bytes>& lanes, std::size_t count)
{
    const std::vector<std::span<const std::uint8_t>> runs(lanes.begin(), lanes.end());
    std::vector<RansSymbol> out(count);
    IrisSlide::decode_rans_lanes(table, runs, out);
    return out;
}

/// splitmix64, the independent encoder's generator, so both draw the same symbols.
std::uint64_t splitmix64 (std::uint64_t& state)
{
    std::uint64_t z = (state += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
/// @p count symbols drawn by the table's own frequencies: the top `precision` bits of each value pick
/// a slot, and the slot's symbol is the one whose cumulative range holds it.
std::vector<RansSymbol> drawn (const std::vector<std::uint16_t>& frequencies, std::uint8_t precision, std::size_t count)
{
    std::uint64_t state = SEED;
    std::vector<RansSymbol> out(count);
    for (auto& s : out) {
        std::uint64_t slot = splitmix64(state) >> (64 - precision);
        s = 0;
        while (slot >= frequencies[s]) slot -= frequencies[s++];
    }
    return out;
}
std::uint64_t fnv1a (const std::vector<Bytes>& lanes)
{
    std::uint64_t h = 0xCBF29CE484222325ull;
    for (const auto& lane : lanes)
        for (const std::uint8_t b : lane) h = (h ^ b) * 0x100000001B3ull;
    return h;
}
std::vector<std::size_t> sizes_of (const std::vector<Bytes>& lanes)
{
    std::vector<std::size_t> out;
    for (const auto& lane : lanes) out.push_back(lane.size());
    return out;
}
} // namespace

TEST_CASE("A table is built only from a row meeting the format's rule, and a row breaking it is refused naming it",
          "[Entropy_01]")
{
    struct Broken { const char* what; std::uint8_t precision; std::vector<std::uint16_t> frequencies; const char* named; };
    const auto broken = GENERATE(
        Broken {"precision 0", 0, {1, 1}, "precision 0"},
        Broken {"precision 17", 17, {1, 1}, "precision 17"},
        Broken {"one symbol", 4, {16}, "1 symbol"},
        Broken {"a zero frequency", 4, {8, 0, 8}, "symbol 1 has frequency 0"},
        Broken {"a sum one short", 4, {8, 7}, "sum to 15"},
        Broken {"a sum one over", 4, {8, 9}, "sum to 17"},
        Broken {"more symbols than slots", 1, {1, 1, 1}, "3 symbols"});
    INFO(broken.what);
    CHECK_THROWS_MATCHES(RansTable(broken.precision, broken.frequencies), std::runtime_error,
                         MessageMatches(ContainsSubstring(broken.named)));

    const RansTable table(12, LAMBDA_10);
    CHECK(table.precision() == 12);
    CHECK(table.symbols() == LAMBDA_10.size());
}

TEST_CASE("Each known vector encodes to the independent encoder's lane runs byte for byte and decodes back",
          "[Entropy_02][Entropy_03][Entropy_05]")
{
    for (const auto& known : known_vectors()) {
        INFO(known.what);
        const RansTable table(known.precision, known.frequencies);
        CHECK(encoded(table, known.symbols, known.lanes.size()) == known.lanes);
        CHECK(decoded(table, known.lanes, known.symbols.size()) == known.symbols);
    }
}

TEST_CASE("A tile of indices drawn by the lambda 10 table encodes to the independent encoder's bytes",
          "[Entropy_03][Entropy_05]")
{
    // The independent encoder's figures for this draw: 4,096 and 4,095 symbols, 4 lanes.
    struct Drawn { std::size_t count; std::vector<std::size_t> sizes; std::uint64_t hash; };
    const auto draw = GENERATE(Drawn {TILE_BLOCKS, {516, 514, 514, 514}, 0x4E38A54F85080657ull},
                               Drawn {TILE_BLOCKS - 1, {516, 514, 514, 514}, 0x11029660516B264Full});
    INFO(draw.count << " symbols");
    const RansTable table(12, LAMBDA_10);
    const auto symbols = drawn(LAMBDA_10, 12, draw.count);
    CHECK(std::vector<RansSymbol>(symbols.begin(), symbols.begin() + 8) == std::vector<RansSymbol> {6, 15, 4, 0, 7, 0, 1, 0});
    const auto lanes = encoded(table, symbols, IrisSlide::RANS_LANES_DEFAULT);
    CHECK(sizes_of(lanes) == draw.sizes);
    CHECK(fnv1a(lanes) == draw.hash);
    CHECK(decoded(table, lanes, draw.count) == symbols);
}

TEST_CASE("One lane codes a 4,096-block tile within 1 % of its entropy", "[Entropy_03]")
{
    const RansTable table(12, LAMBDA_10);
    const auto symbols = drawn(LAMBDA_10, 12, TILE_BLOCKS);
    std::array<double, 16> count {};
    for (const auto s : symbols) count[s] += 1;
    double bits = 0;
    for (const double c : count)
        if (c > 0) bits -= c * std::log2(c / double(TILE_BLOCKS));
    const auto lanes = encoded(table, symbols, 1);
    const double coded_bits = 8.0 * double(lanes[0].size());
    INFO("coded " << coded_bits << " bits against an entropy of " << bits);
    CHECK(coded_bits < 1.01 * bits);
}

TEST_CASE("Encoding then decoding gives the symbols back for random tables, lane counts and lengths",
          "[Entropy_02][Entropy_03]")
{
    constexpr int SEEDS = 20;
    for (int seed = 0; seed < SEEDS; ++seed) {
        std::mt19937_64 random(SEED + std::uint64_t(seed));
        const auto precision = std::uint8_t(1 + random() % IrisSlide::RANS_PRECISION_MAX);
        const std::size_t slots = std::size_t{1} << precision;
        const std::size_t symbols = 2 + random() % std::min<std::size_t>(slots - 1, TILE_BLOCKS);
        // Every symbol 1, then the rest of the slots given one at a time to random symbols, so some
        // stay at 1 (the rarest a symbol can be) and some take most of the range.
        std::vector<std::uint16_t> frequencies(symbols, 1);
        for (std::size_t left = slots - symbols; left > 0; --left) ++frequencies[random() % (random() % symbols + 1)];
        const std::size_t lanes = 1 + random() % IrisSlide::RANS_LANES_MAX;
        const std::size_t length = random() % (2 * TILE_BLOCKS + 1);
        std::vector<RansSymbol> sequence(length);
        for (auto& s : sequence) s = RansSymbol(random() % symbols);
        INFO("seed " << seed << ": precision " << int(precision) << ", " << symbols << " symbols, " << lanes << " lanes, "
                     << length << " blocks");
        const RansTable table(precision, frequencies);
        const auto runs = encoded(table, sequence, lanes);
        for (const auto& run : runs) CHECK(run.size() <= IrisSlide::rans_lane_bound((length + lanes - 1) / lanes));
        CHECK(decoded(table, runs, length) == sequence);
    }
}

TEST_CASE("A stream that breaks the format is refused naming its lane, and nothing outside a run is read",
          "[Entropy_02]")
{
    const RansTable table(12, LAMBDA_10);
    const auto symbols = drawn(LAMBDA_10, 12, 256);
    const auto lanes = encoded(table, symbols, IrisSlide::RANS_LANES_DEFAULT);

    SECTION("every truncation of a lane") {
        for (std::size_t lane = 0; lane < lanes.size(); ++lane)
            for (std::size_t cut = 0; cut < lanes[lane].size(); ++cut) {
                auto damaged = lanes;
                damaged[lane].resize(cut);
                INFO("lane " << lane << " cut to " << cut << " bytes");
                CHECK_THROWS_MATCHES(decoded(table, damaged, symbols.size()), std::runtime_error,
                                     MessageMatches(ContainsSubstring("lane " + std::to_string(lane))));
            }
    }
    SECTION("a byte appended to a lane") {
        auto damaged = lanes;
        damaged[2].push_back(0);
        CHECK_THROWS_MATCHES(decoded(table, damaged, symbols.size()), std::runtime_error,
                             MessageMatches(ContainsSubstring("lane 2")));
    }
    SECTION("a state below 2^16") {
        auto damaged = lanes;
        damaged[1][2] = 0;
        damaged[1][3] = 0;
        CHECK_THROWS_MATCHES(decoded(table, damaged, symbols.size()), std::runtime_error,
                             MessageMatches(ContainsSubstring("lane 1")));
    }
    SECTION("fewer symbols asked for than the stream holds") {
        CHECK_THROWS_MATCHES(decoded(table, lanes, symbols.size() - 1), std::runtime_error,
                             MessageMatches(ContainsSubstring("lane")));
    }
    SECTION("no lanes, and more lanes than the format allows") {
        CHECK_THROWS_MATCHES(decoded(table, {}, symbols.size()), std::runtime_error,
                             MessageMatches(ContainsSubstring("0 lanes")));
        const std::vector<Bytes> many(IrisSlide::RANS_LANES_MAX + 1, Bytes {0x00, 0x00, 0x01, 0x00});
        CHECK_THROWS_MATCHES(decoded(table, many, 0), std::runtime_error, MessageMatches(ContainsSubstring("256 lanes")));
    }
}

TEST_CASE("Every bit flip of a stream is refused or decodes, reading nothing outside its runs", "[Entropy_02]")
{
    // A flipped refill word can decode to other symbols and still end on 2^16, so detection is
    // partial: measured 2026-12-02, 1,000 of these 1,120 flips are refused and 120 decode to other
    // indices, since the stream carries no hash. The counts are exact for this fixed stream, so a
    // change to either means the coder's bytes or its checks changed. What holds for every flip is
    // that the decode stays inside the runs, which the AddressSanitizer build checks.
    const RansTable table(12, LAMBDA_10);
    const auto symbols = drawn(LAMBDA_10, 12, 256);
    const auto lanes = encoded(table, symbols, IrisSlide::RANS_LANES_DEFAULT);
    std::size_t flips = 0, refused = 0;
    for (std::size_t lane = 0; lane < lanes.size(); ++lane)
        for (std::size_t byte = 0; byte < lanes[lane].size(); ++byte)
            for (int bit = 0; bit < 8; ++bit) {
                auto damaged = lanes;
                damaged[lane][byte] ^= std::uint8_t(1u << bit);
                ++flips;
                try {
                    decoded(table, damaged, symbols.size());
                } catch (const std::runtime_error&) {
                    ++refused;
                }
            }
    CHECK(flips == 1120);
    CHECK(refused == 1000);
}

TEST_CASE("The encoder refuses a symbol outside its table, no lanes, and scratch too small", "[Entropy_03]")
{
    const RansTable table(12, LAMBDA_10);
    const std::vector<RansSymbol> symbols {3, 16, 1};
    CHECK_THROWS_MATCHES(encoded(table, symbols, 1), std::runtime_error, MessageMatches(ContainsSubstring("symbol 16")));
    CHECK_THROWS_MATCHES(encoded(table, {}, 0), std::runtime_error, MessageMatches(ContainsSubstring("0 lanes")));
    Bytes scratch(IrisSlide::rans_scratch_bytes(TILE_BLOCKS, 4) - 1);
    std::vector<std::span<const std::uint8_t>> runs(4);
    const auto tile = drawn(LAMBDA_10, 12, TILE_BLOCKS);
    CHECK_THROWS_MATCHES(IrisSlide::encode_rans_lanes(table, tile, scratch, runs), std::runtime_error,
                         MessageMatches(ContainsSubstring("bytes of scratch")));
}

TEST_CASE("Frequencies from counts meet the format's rule, ties going to the lower symbol, as the independent encoder gives them",
          "[Entropy_04]")
{
    struct Counted { std::vector<std::uint64_t> counts; std::uint8_t precision; std::vector<std::uint16_t> frequencies; };
    const auto counted = GENERATE(
        Counted {{164, 256, 256, 256, 256, 256, 256, 256, 256, 256, 256, 256, 256, 256, 256, 256}, 12, LAMBDA_10},
        Counted {{0, 0, 5, 1}, 4, {1, 1, 11, 3}},
        Counted {{0, 0, 0}, 2, {2, 1, 1}},
        Counted {{7, 7, 7}, 3, {3, 3, 2}});
    const auto frequencies = IrisSlide::rans_frequencies_from_counts(counted.counts, counted.precision);
    CHECK(frequencies == counted.frequencies);
    CHECK_NOTHROW(RansTable(counted.precision, frequencies));
    CHECK_THROWS_MATCHES(IrisSlide::rans_frequencies_from_counts(std::vector<std::uint64_t> {1, 2, 3, 4, 5}, 2),
                         std::runtime_error, MessageMatches(ContainsSubstring("5 symbols")));
}

TEST_CASE("The encoder writes 12-bit tables up to 256 codebook entries and 16-bit tables above", "[Entropy_04]")
{
    CHECK(IrisSlide::rans_precision_for(16) == IrisSlide::RANS_PRECISION_DEFAULT);
    CHECK(IrisSlide::rans_precision_for(IrisSlide::RANS_SYMBOLS_AT_DEFAULT) == IrisSlide::RANS_PRECISION_DEFAULT);
    CHECK(IrisSlide::rans_precision_for(IrisSlide::RANS_SYMBOLS_AT_DEFAULT + 1) == IrisSlide::RANS_PRECISION_MAX);
}

TEST_CASE("One table serves eight threads decoding at once", "[Entropy_05]")
{
    constexpr std::size_t THREADS = 8, ROUNDS = 50;
    const RansTable table(12, LAMBDA_10);
    const auto symbols = drawn(LAMBDA_10, 12, TILE_BLOCKS);
    const auto lanes = encoded(table, symbols, IrisSlide::RANS_LANES_DEFAULT);
    std::array<std::size_t, THREADS> wrong {};
    std::vector<std::thread> threads;
    for (std::size_t t = 0; t < THREADS; ++t)
        threads.emplace_back([&table, &lanes, &symbols, &wrong, t] {
            for (std::size_t r = 0; r < ROUNDS; ++r) wrong[t] += decoded(table, lanes, symbols.size()) != symbols;
        });
    for (auto& thread : threads) thread.join();
    for (std::size_t t = 0; t < THREADS; ++t) CHECK(wrong[t] == 0);
}
