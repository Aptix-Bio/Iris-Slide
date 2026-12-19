// Copyright (c) 2026 Aptix Bio
//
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
#include "IFE_Bytes.hpp"   // Iris::File::load and store: the one place byte order is written

#include <algorithm>
#include <array>
#include <string>
#include <stdexcept>

namespace IrisSlide {
namespace {
constexpr unsigned REFILL_BITS = Iris::File::constants::RANS_REFILL_BITS;
/// The counts' sum stays below 2^48, so a count times a share of at most 2^16 still fits 64 bits.
constexpr std::uint64_t COUNTS_LIMIT = std::uint64_t{1} << (64 - RANS_PRECISION_MAX);

// The coder's state and refill are stored as these integer types, little-endian through IFE's load
// and store, and its arithmetic relies on the couplings IFE's specification states between its
// parameters: the floor is 2^(STATE - REFILL), and the precision fits STATE - REFILL.
using RansState  = std::uint32_t;
using RansRefill = std::uint16_t;
static_assert(RANS_STATE_BYTES == sizeof(RansState) && RANS_REFILL_BYTES == sizeof(RansRefill));
static_assert(RANS_STATE_FLOOR == RansState{1} << (RANS_STATE_BITS - REFILL_BITS));
static_assert(RANS_PRECISION_MAX <= RANS_STATE_BITS - REFILL_BITS);
/// The rule IFE states for a row's shape, checked where a row is built and where one is computed.
void check_shape (std::uint8_t precision, std::size_t symbols)
{
    if (precision < RANS_PRECISION_MIN || precision > RANS_PRECISION_MAX)
        throw std::runtime_error("rANS table: precision " + std::to_string(precision) + " is outside " +
                                 std::to_string(RANS_PRECISION_MIN) + " to " + std::to_string(RANS_PRECISION_MAX));
    const std::size_t slots = std::size_t{1} << precision;
    if (symbols < RANS_SYMBOLS_MIN || symbols > slots)
        throw std::runtime_error("rANS table: " + std::to_string(symbols) + " symbol" + (symbols == 1 ? "" : "s") + ", where " +
                                 std::to_string(RANS_SYMBOLS_MIN) + " to " + std::to_string(slots) + " fit precision " +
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
    // Pre: none; the row is checked against IFE's rule before the tables are built from it.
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
    // Pre: none; the shape and the counts' sum are checked before any arithmetic on them.
    check_shape(precision, counts.size());
    std::uint64_t total = 0;
    for (const std::uint64_t c : counts) {
        if (c >= COUNTS_LIMIT || total + c >= COUNTS_LIMIT)
            throw std::runtime_error("rANS table: the counts sum to 2^48 or more at a count of " + std::to_string(c));
        total += c;
    }
    const bool none = total == 0;   // no symbol seen: shared as if each were seen once
    if (none) total = counts.size();
    const std::uint64_t slots = std::uint64_t{1} << precision;
    const std::uint64_t share = slots - counts.size();
    const auto weight = [&counts, none](std::size_t s) { return none ? std::uint64_t{1} : counts[s]; };
    std::vector<std::uint16_t> frequencies(counts.size());
    std::vector<std::size_t> order(counts.size());
    std::uint64_t given = 0;
    for (std::size_t s = 0; s < counts.size(); ++s) {
        frequencies[s] = static_cast<std::uint16_t>(1 + weight(s) * share / total);
        given += frequencies[s];
        order[s] = s;
    }
    // What the rounding left goes one each to the largest remainders; stable_sort keeps a tie in
    // symbol order, so the lower symbol takes it.
    const auto remainder = [&weight, share, total](std::size_t s) { return weight(s) * share % total; };
    std::stable_sort(order.begin(), order.end(), [&remainder](std::size_t a, std::size_t b) { return remainder(a) > remainder(b); });
    for (std::size_t k = 0; given < slots; ++k, ++given) ++frequencies[order[k]];
    return frequencies;
}

// RTM Entropy_03
void encode_rans_lanes (const RansTable& table, std::span<const RansSymbol> symbols, std::span<std::uint8_t> scratch,
                        std::span<std::span<const std::uint8_t>> lanes)
{
    // Pre: 1 to RANS_LANES_MAX lanes, scratch of rans_scratch_bytes, every symbol below
    // table.symbols(); each is checked here before anything is written.
    check_lanes(lanes.size());
    const std::size_t count = lanes.size();
    const std::size_t slice = rans_lane_bound(rans_lane_symbols(symbols.size(), count));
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
        const std::size_t mine = symbols.size() > lane ? rans_lane_symbols(symbols.size() - lane, count) : 0;
        for (std::size_t written = 0; written < mine; ++written) {
            const std::size_t k = mine - 1 - written;   // the lane's symbols, last first
            const RansSymbol s = symbols[lane + k * count];
            const std::uint32_t f = frequency[s];
            // Refilled down below 2^(32 - P) * f first, so the encoded state stays below 2^32.
            if (std::uint64_t{x} >= (std::uint64_t{1} << (RANS_STATE_BITS - precision)) * f) {
                at -= RANS_REFILL_BYTES;
                Iris::File::store<RansRefill>(at, static_cast<RansRefill>(x));
                x >>= REFILL_BITS;
            }
            x = ((x / f) << precision) + x % f + cumulative[s];
        }
        at -= RANS_STATE_BYTES;
        Iris::File::store<RansState>(at, x);
        lanes[lane] = std::span<const std::uint8_t>(at, static_cast<std::size_t>(end - at));
    }
}

// RTM Entropy_02
void decode_rans_lanes (const RansTable& table, std::span<const std::span<const std::uint8_t>> lanes,
                        std::span<RansSymbol> symbols)
{
    // Pre: 1 to RANS_LANES_MAX runs, each holding at least its state; checked here. A run's length is
    // otherwise unchecked until each refill, which is checked against the run's end before it reads.
    check_lanes(lanes.size());
    // Only the first lanes.size() entries are set and read, so the rest are left unset: zeroing all
    // RANS_LANES_MAX of them took a 4-lane tile's decode from 7.2 to 8.4 us (macOS arm64, 2026-12-02).
    std::array<std::uint32_t, RANS_LANES_MAX> x;
    std::array<const std::uint8_t*, RANS_LANES_MAX> at, end;
    for (std::size_t lane = 0; lane < lanes.size(); ++lane) {
        const auto run = lanes[lane];
        if (run.size() < RANS_STATE_BYTES)
            throw std::runtime_error("rANS: lane " + std::to_string(lane) + " is " + std::to_string(run.size()) +
                                     " bytes, shorter than its " + std::to_string(RANS_STATE_BYTES) + "-byte state");
        x[lane] = Iris::File::load<RansState>(run.data());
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
            x[lane] = x[lane] << REFILL_BITS | Iris::File::load<RansRefill>(at[lane]);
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
