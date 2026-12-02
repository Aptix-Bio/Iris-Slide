//
//  IrisSlideRans.hpp
//  Iris
//
//  The rANS coder of the CIPHER block's per-tile index streams (ARCHITECTURE D32): one codebook
//  index a 4x4 block, coded against the slide's static frequency table with a 32-bit state and
//  16-bit refills, in lanes. The Iris File Extension (IFE) owns the stream's framing (its lane count
//  and lengths) and the table's field widths; this coder takes and returns the lanes' runs, so the
//  framing has one definition, and its constants below are the limits of the rANS arithmetic.
//
#ifndef IrisSlideRans_hpp
#define IrisSlideRans_hpp
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace IrisSlide {
// RTM Entropy_01
/// A codebook index: 16 bits hold every alphabet a 16-bit table can code (decided 2026-12-02).
using RansSymbol = std::uint16_t;
/// The state's width and the floor it is kept at or above: the state lives in
/// [RANS_STATE_FLOOR, 2^RANS_STATE_BITS), so one refill of RANS_REFILL_BYTES a symbol keeps it
/// there whatever the table. A lane's run starts with the state in RANS_STATE_BYTES, little-endian.
/// A 64-bit state with 32-bit refills was measured against it on 2026-12-02 and decoded no faster
/// at 4 lanes, while it stored 8 to 16 more bytes a tile and encoded 5 to 42 % slower.
constexpr unsigned      RANS_STATE_BITS         = 32;
constexpr std::uint32_t RANS_STATE_FLOOR        = 1u << 16;
constexpr std::size_t   RANS_STATE_BYTES        = 4;
constexpr std::size_t   RANS_REFILL_BYTES       = 2;
/// The table's probability bits. One refill a symbol holds only while the precision is at most the
/// refill's width, so RANS_PRECISION_MAX is 16. The encoder writes RANS_PRECISION_DEFAULT, an 8 KiB
/// decode table, up to RANS_SYMBOLS_AT_DEFAULT codebook entries and RANS_PRECISION_MAX above, so a
/// rare entry's floor of one count costs little (decided 2026-12-02).
constexpr std::uint8_t  RANS_PRECISION_MIN      = 1;
constexpr std::uint8_t  RANS_PRECISION_DEFAULT  = 12;
constexpr std::uint8_t  RANS_PRECISION_MAX      = 16;
constexpr std::size_t   RANS_SYMBOLS_MIN        = 2;
constexpr std::size_t   RANS_SYMBOLS_AT_DEFAULT = 256;
/// The encoder's lane count (decided 2026-12-02: 4 lanes decode 3.5 to 4 times faster than one,
/// for 8 bytes a lane), and the most the decoder keeps states for on its stack, the most IFE's
/// one-byte lane count can name.
constexpr std::size_t   RANS_LANES_DEFAULT      = 4;
constexpr std::size_t   RANS_LANES_MAX          = 255;

/// One row of a slide's ENTROPY_TABLES: each symbol's frequency and cumulative count, and the
/// symbol of each of the 2^precision slots, built once a slide and read by any number of threads.
/// Throws std::runtime_error naming the value for a row that breaks IFE's rule: a precision outside
/// RANS_PRECISION_MIN to RANS_PRECISION_MAX, fewer than RANS_SYMBOLS_MIN symbols or more than
/// 2^precision, a frequency of 0, or frequencies that do not sum to 2^precision.
class RansTable {
public:
    RansTable (std::uint8_t precision, std::span<const std::uint16_t> frequencies);

    [[nodiscard]] std::uint8_t                    precision    () const noexcept { return _precision; }
    [[nodiscard]] std::size_t                     symbols      () const noexcept { return _frequency.size(); }
    [[nodiscard]] std::span<const std::uint32_t>  frequencies  () const noexcept { return _frequency; }
    /// symbols() + 1 entries: the first slot of each symbol, then 2^precision.
    [[nodiscard]] std::span<const std::uint32_t>  cumulative   () const noexcept { return _cumulative; }
    /// 2^precision entries: the symbol each slot decodes to.
    [[nodiscard]] std::span<const RansSymbol>     slot_symbols () const noexcept { return _slot_symbol; }

private:
    std::uint8_t                 _precision = 0;
    std::vector<std::uint32_t>   _frequency;
    std::vector<std::uint32_t>   _cumulative;
    std::vector<RansSymbol>      _slot_symbol;
};

// RTM Entropy_04
/// The precision the encoder writes for a codebook of @p symbols entries.
constexpr std::uint8_t rans_precision_for (std::size_t symbols) noexcept
{
    return symbols <= RANS_SYMBOLS_AT_DEFAULT ? RANS_PRECISION_DEFAULT : RANS_PRECISION_MAX;
}
/// A row meeting IFE's rule from the symbols' @p counts: every symbol 1, the other 2^precision - n
/// slots shared in proportion to the counts (rounded down), and what is left one each to the largest
/// remainders, ties to the lower symbol, in integer arithmetic, so every platform gives the same row.
/// Counts that are all 0 share as if each were 1. Throws std::runtime_error for fewer than
/// RANS_SYMBOLS_MIN symbols or more than 2^precision, a precision outside RANS_PRECISION_MIN to
/// RANS_PRECISION_MAX, or counts summing to 2^48 or more.
std::vector<std::uint16_t> rans_frequencies_from_counts (std::span<const std::uint64_t> counts, std::uint8_t precision);

// RTM Entropy_03
/// The symbols the fullest of @p lanes lanes holds when @p symbols symbols are dealt round-robin:
/// block i goes to lane i mod lanes, so the first lanes take one more when the deal is uneven.
constexpr std::size_t rans_lane_symbols (std::size_t symbols, std::size_t lanes) noexcept
{
    return lanes == 0 ? 0 : (symbols + lanes - 1) / lanes;
}
/// The most bytes a lane of @p symbols symbols takes: its state, and at most one refill a symbol.
constexpr std::size_t rans_lane_bound (std::size_t symbols) noexcept
{
    return RANS_STATE_BYTES + RANS_REFILL_BYTES * symbols;
}
/// The scratch encode_rans_lanes needs for @p symbols symbols in @p lanes lanes: one lane bound each.
constexpr std::size_t rans_scratch_bytes (std::size_t symbols, std::size_t lanes) noexcept
{
    return lanes * rans_lane_bound(rans_lane_symbols(symbols, lanes));
}
/// Encodes @p symbols in @p lanes.size() lanes, block i in lane i mod the lane count, each lane
/// written into its own rans_lane_bound slice of @p scratch; lanes[l] is set to lane l's run there,
/// ready for IFE's Builder to frame. Throws std::runtime_error naming the value for a lane count
/// outside 1 to RANS_LANES_MAX, @p scratch smaller than rans_scratch_bytes, or a symbol the table
/// does not hold.
void encode_rans_lanes (const RansTable& table, std::span<const RansSymbol> symbols, std::span<std::uint8_t> scratch,
                        std::span<std::span<const std::uint8_t>> lanes);

// RTM Entropy_02
/// Decodes the lanes' runs, as IFE slices them, into @p symbols, whose size is the block count the
/// caller takes from the tile's own size. Throws std::runtime_error naming the lane and the value
/// for a lane count outside 1 to RANS_LANES_MAX, a run shorter than its state, a state below
/// RANS_STATE_FLOOR, a refill past the end of a run, or a lane that does not end on
/// RANS_STATE_FLOOR with its run consumed; nothing outside a run is read. On a throw, @p symbols'
/// contents are undefined.
void decode_rans_lanes (const RansTable& table, std::span<const std::span<const std::uint8_t>> lanes,
                        std::span<RansSymbol> symbols);
} // namespace IrisSlide
#endif /* IrisSlideRans_hpp */
