//
//  IrisSlideRans.cpp
//  Iris
//
//  rANS as Duda published it (arXiv:1311.2540), interleaved as Giesen did (arXiv:1402.3392), written
//  from the papers. A symbol s of frequency f and cumulative count c moves the state x to
//  floor(x / f) * 2^P + x mod f + c when encoding; the decoder reads s from x's low P bits and
//  inverts the map. With the state in [2^16, 2^32) and P at most 16, one 16-bit refill a symbol
//  keeps it there, so each step reads at most one word and the stream is the same for any decoder.
//
#include "IrisSlideRans.hpp"

#include <algorithm>
#include <array>
#include <string>
#include <stdexcept>

namespace IrisSlide {
namespace {
constexpr unsigned REFILL_BITS = 16;
constexpr std::uint64_t COUNTS_LIMIT = std::uint64_t{1} << 48;   // a count times 2^16 still fits 64 bits

std::uint32_t load_state (const std::uint8_t* at) noexcept
{
    return std::uint32_t{at[0]} | std::uint32_t{at[1]} << 8 | std::uint32_t{at[2]} << 16 | std::uint32_t{at[3]} << 24;
}
void store_state (std::uint8_t* at, std::uint32_t state) noexcept
{
    for (std::size_t b = 0; b < RANS_STATE_BYTES; ++b) at[b] = static_cast<std::uint8_t>(state >> (8 * b));
}
/// The rule IFE states for a row, checked where a row is built and where one is computed.
void check_shape (std::uint8_t precision, std::size_t symbols)
{
    if (precision < 1 || precision > RANS_PRECISION_MAX)
        throw std::runtime_error("rANS table: precision " + std::to_string(precision) + " is outside 1 to " +
                                 std::to_string(RANS_PRECISION_MAX));
    if (symbols < 2 || symbols > (std::size_t{1} << precision))
        throw std::runtime_error("rANS table: " + std::to_string(symbols) + " symbol" + (symbols == 1 ? "" : "s") +
                                 ", where 2 to " + std::to_string(std::size_t{1} << precision) + " fit precision " +
                                 std::to_string(precision));
}
void check_lanes (std::size_t lanes)
{
    if (lanes == 0 || lanes > RANS_LANES_MAX)
        throw std::runtime_error("rANS: " + std::to_string(lanes) + " lanes, where 1 to " + std::to_string(RANS_LANES_MAX) +
                                 " are coded");
}
} // namespace

// RTM Entropy_01
RansTable::RansTable (std::uint8_t precision, std::span<const std::uint16_t> frequencies) :
_precision(precision)
{
    check_shape(precision, frequencies.size());
    _frequency.assign(frequencies.begin(), frequencies.end());
    _cumulative.assign(frequencies.size() + 1, 0);
    for (std::size_t s = 0; s < frequencies.size(); ++s) {
        if (frequencies[s] == 0)
            throw std::runtime_error("rANS table: symbol " + std::to_string(s) + " has frequency 0, where every symbol needs 1");
        _cumulative[s + 1] = _cumulative[s] + frequencies[s];
    }
    if (_cumulative.back() != (std::uint32_t{1} << precision))
        throw std::runtime_error("rANS table: the frequencies sum to " + std::to_string(_cumulative.back()) + ", where precision " +
                                 std::to_string(precision) + " needs " + std::to_string(std::uint32_t{1} << precision));
    _slot_symbol.resize(_cumulative.back());
    for (std::size_t s = 0; s < frequencies.size(); ++s)
        std::fill(_slot_symbol.begin() + static_cast<std::ptrdiff_t>(_cumulative[s]),
                  _slot_symbol.begin() + static_cast<std::ptrdiff_t>(_cumulative[s + 1]), static_cast<RansSymbol>(s));
}

// RTM Entropy_04
std::vector<std::uint16_t> rans_frequencies_from_counts (std::span<const std::uint64_t> counts, std::uint8_t precision)
{
    check_shape(precision, counts.size());
    std::uint64_t total = 0;
    for (const std::uint64_t c : counts) {
        if (c >= COUNTS_LIMIT || total + c >= COUNTS_LIMIT)
            throw std::runtime_error("rANS table: the counts sum past 2^48 at a count of " + std::to_string(c));
        total += c;
    }
    const bool none = total == 0;   // no symbol seen: shared as if each were seen once
    if (none) total = counts.size();
    const std::uint64_t share = (std::uint64_t{1} << precision) - counts.size();
    std::vector<std::uint16_t> frequencies(counts.size());
    std::vector<std::size_t> order(counts.size());
    std::uint64_t given = 0;
    for (std::size_t s = 0; s < counts.size(); ++s) {
        const std::uint64_t weight = none ? 1 : counts[s];
        frequencies[s] = static_cast<std::uint16_t>(1 + weight * share / total);
        given += frequencies[s];
        order[s] = s;
    }
    // What the rounding left goes one each to the largest remainders; stable_sort keeps a tie in
    // symbol order, so the lower symbol takes it.
    const auto remainder = [&](std::size_t s) { return (none ? 1 : counts[s]) * share % total; };
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return remainder(a) > remainder(b); });
    for (std::size_t k = 0; given < (std::uint64_t{1} << precision); ++k, ++given) ++frequencies[order[k]];
    return frequencies;
}

// RTM Entropy_03
void encode_rans_lanes (const RansTable& table, std::span<const RansSymbol> symbols, std::span<std::uint8_t> scratch,
                        std::span<std::span<const std::uint8_t>> lanes)
{
    // Pre: none; the lane count, the scratch and every symbol are checked before anything is written.
    check_lanes(lanes.size());
    const std::size_t count = lanes.size();
    const std::size_t slice = rans_lane_bound((symbols.size() + count - 1) / count);
    if (scratch.size() < count * slice)
        throw std::runtime_error("rANS: " + std::to_string(scratch.size()) + " bytes of scratch, where " +
                                 std::to_string(count) + " lanes of " + std::to_string(symbols.size()) + " symbols need " +
                                 std::to_string(count * slice));
    const auto frequency = table.frequencies();
    const auto cumulative = table.cumulative();
    for (std::size_t i = 0; i < symbols.size(); ++i)
        if (symbols[i] >= table.symbols())
            throw std::runtime_error("rANS: symbol " + std::to_string(symbols[i]) + " at block " + std::to_string(i) +
                                     ", where the table holds " + std::to_string(table.symbols()));
    const unsigned precision = table.precision();
    for (std::size_t lane = 0; lane < count; ++lane) {
        // The lane is written backwards from the end of its slice, the last symbol first, so the
        // decoder reads it forwards; the final state goes in front.
        std::uint8_t* const end = scratch.data() + (lane + 1) * slice;
        std::uint8_t* at = end;
        std::uint32_t x = RANS_STATE_FLOOR;
        const std::size_t mine = symbols.size() > lane ? (symbols.size() - lane + count - 1) / count : 0;
        for (std::size_t k = mine; k-- > 0;) {
            const RansSymbol s = symbols[lane + k * count];
            const std::uint32_t f = frequency[s];
            // x stays below 2^(32 - P) * f, so the encoded state stays below 2^32.
            if (std::uint64_t{x} >= (std::uint64_t{1} << (32 - precision)) * f) {
                at -= RANS_REFILL_BYTES;
                at[0] = static_cast<std::uint8_t>(x);
                at[1] = static_cast<std::uint8_t>(x >> 8);
                x >>= REFILL_BITS;
            }
            x = ((x / f) << precision) + x % f + cumulative[s];
        }
        at -= RANS_STATE_BYTES;
        store_state(at, x);
        lanes[lane] = std::span<const std::uint8_t>(at, static_cast<std::size_t>(end - at));
    }
}

// RTM Entropy_02
void decode_rans_lanes (const RansTable& table, std::span<const std::span<const std::uint8_t>> lanes,
                        std::span<RansSymbol> symbols)
{
    // Pre: none; each run is checked before it is read, and every refill against its run's end.
    check_lanes(lanes.size());
    // Only the first lanes.size() entries are written and read, so the rest are left unset: zeroing
    // all RANS_LANES_MAX of them would cost a tile's decode more than its 4 lanes need.
    std::array<std::uint32_t, RANS_LANES_MAX> x;
    std::array<const std::uint8_t*, RANS_LANES_MAX> at, end;
    for (std::size_t lane = 0; lane < lanes.size(); ++lane) {
        const auto run = lanes[lane];
        if (run.size() < RANS_STATE_BYTES)
            throw std::runtime_error("rANS: lane " + std::to_string(lane) + " is " + std::to_string(run.size()) +
                                     " bytes, shorter than its " + std::to_string(RANS_STATE_BYTES) + "-byte state");
        x[lane] = load_state(run.data());
        if (x[lane] < RANS_STATE_FLOOR)
            throw std::runtime_error("rANS: lane " + std::to_string(lane) + " starts at state " + std::to_string(x[lane]) +
                                     ", below " + std::to_string(RANS_STATE_FLOOR));
        at[lane] = run.data() + RANS_STATE_BYTES;
        end[lane] = run.data() + run.size();
    }
    const unsigned precision = table.precision();
    const std::uint32_t mask = (std::uint32_t{1} << precision) - 1;
    const std::uint32_t* const frequency = table.frequencies().data();
    const std::uint32_t* const cumulative = table.cumulative().data();
    const RansSymbol* const slot_symbol = table.slot_symbols().data();
    std::size_t lane = 0;
    for (std::size_t i = 0; i < symbols.size(); ++i) {
        const std::uint32_t slot = x[lane] & mask;
        const RansSymbol s = slot_symbol[slot];
        symbols[i] = s;
        x[lane] = frequency[s] * (x[lane] >> precision) + slot - cumulative[s];
        if (x[lane] < RANS_STATE_FLOOR) {
            if (end[lane] - at[lane] < static_cast<std::ptrdiff_t>(RANS_REFILL_BYTES))
                throw std::runtime_error("rANS: lane " + std::to_string(lane) + " ends before block " + std::to_string(i) +
                                         "'s refill");
            x[lane] = x[lane] << REFILL_BITS | std::uint32_t{at[lane][0]} | std::uint32_t{at[lane][1]} << 8;
            at[lane] += RANS_REFILL_BYTES;
        }
        lane = lane + 1 == lanes.size() ? 0 : lane + 1;
    }
    for (std::size_t l = 0; l < lanes.size(); ++l)
        if (x[l] != RANS_STATE_FLOOR || at[l] != end[l])
            throw std::runtime_error("rANS: lane " + std::to_string(l) + " ends at state " + std::to_string(x[l]) + " with " +
                                     std::to_string(end[l] - at[l]) + " bytes unread, where a whole lane ends at " +
                                     std::to_string(RANS_STATE_FLOOR) + " with none: the stream is corrupt");
}
} // namespace IrisSlide
