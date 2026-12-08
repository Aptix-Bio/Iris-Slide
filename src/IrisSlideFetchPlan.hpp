//
//  IrisSlideFetchPlan.hpp
//  Iris
//
//  The span one range request fetches for a tile popped from the pending queue (ARCHITECTURE D13,
//  FetchMissing_20.4). Planning reads the byte-order index and the tiles' states and writes
//  nothing: the caller claims the span's tiles by compare-and-swap afterwards. It costs tens of
//  nanoseconds against a request's tens of milliseconds, so it looks both ways and sizes the fetch
//  from the side holding more of the wanted tiles.
//
#ifndef IrisSlideFetchPlan_hpp
#define IrisSlideFetchPlan_hpp
#include <concepts>
#include <cstdint>
#include <span>
#include <type_traits>

#include "IrisSlideByteOrderIndex.hpp"
#include "IrisSlidePhantom.hpp"   // RequestBytes

namespace IrisSlide {
/// What the planner needs to know of a tile: whether a view wants it, and whether a fetch in flight
/// or a landed one already has its bytes.
enum class TileState : std::uint8_t {
    FREE,       ///< no view wants it and no fetch is getting it
    WANTED,     ///< a view wants it and no fetch is getting it
    GETTING,    ///< claimed by a fetch in flight
    RESIDENT,   ///< landed: its bytes are in the arena and its frame is checked
};

/// Reads a tile's state without throwing; the planner, which is `noexcept`, calls it for the tiles
/// near the popped one.
template <class F>
concept TileStateOf = std::is_nothrow_invocable_v<const F&, Iris::TileIndex> &&
                      std::same_as<std::invoke_result_t<const F&, Iris::TileIndex>, TileState>;

// RTM Phantom_04
/// Plans the fetch for the tile at @p popped, which the caller has taken from the pending queue.
///
/// Each side of the tile, toward the start of the file and toward its end, is read as far as the request's most
/// (@p request_size) reaches from the popped tile, stopping before a GETTING or RESIDENT tile so no fetch spans bytes
/// another fetch is getting or the phantom already has: a span is one run of tiles still to fetch. The side
/// with more WANTED tiles in reach is chosen; on a tie, the side whose farthest wanted tile is nearer, its
/// wanted tiles being more concentrated; on a tie again, the end of the file. The span runs from the popped
/// tile to the chosen side's farthest wanted tile, then takes the other side's wanted tiles that still fit in
/// the request. A span shorter than the request's least then takes the free tiles beside it, the chosen side
/// first, until it reaches the least or the walk would stop, so one round trip is not spent on one small tile.
/// Leaves do not bound it: the byte-order index runs across them.
///
/// That is the plan for a transport carrying one request at a time (@p in_flight ONE), whose next reads use
/// the tiles a request takes between and beside the wanted ones. For one carrying many (MANY) a request is
/// one run of wanted tiles: each side's walk ends the run at the first tile no read wants, and looks on to the
/// request's most only to learn whether another read waits beyond it, a wanted tile or one another fetch is
/// getting. The run is padded to the least only when no read waits on either side, a lone read, since a read
/// waiting beyond gets a request of its own at the same time and padding toward it would move the bytes
/// between (decided 2026-12-08, D13). A tile another fetch is getting within the most counts as a read
/// waiting, beside the run or past a free tile, so a request near another in flight is not padded either.
///
/// @p tiles are IFE's tile entries in global tile index order, those @p index was built from;
/// @p popped is below `index.encoded()`.
template <TileStateOf StateOf>
[[nodiscard]] RankSpan plan_fetch(const ByteOrderIndex& index, std::span<const Iris::File::Abstraction::TileEntry> tiles,
                                   ByteRank popped, RequestBytes request_size, RequestsInFlight in_flight,
                                   const StateOf& state_of) noexcept;

// ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~ //
// MARK: - Implementation
// ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~ //

namespace detail {
/// A direction in the file from the span planned so far.
enum class Toward : std::uint8_t { START, END };
/// What lies one way within the request: the wanted tiles in reach and the rank of the farthest, and
/// whether another read waits beyond them (a wanted tile past the run, or a tile another fetch is getting).
struct Reach {
    std::uint32_t wanted   = 0;
    std::uint32_t farthest = 0;
    bool          others   = false;
};
} // namespace detail

template <TileStateOf StateOf>
RankSpan plan_fetch(const ByteOrderIndex& index, std::span<const Iris::File::Abstraction::TileEntry> tiles,
                     ByteRank popped, RequestBytes request_size, RequestsInFlight in_flight,
                     const StateOf& state_of) noexcept
{
    const Iris::File::Size request_bytes = request_size.most;
    using detail::Toward;
    const auto entry_at = [&index, tiles](std::uint32_t rank) -> const Iris::File::Abstraction::TileEntry& {
        return tiles[index.tile_at(ByteRank{rank})];
    };
    const auto bytes = [&entry_at](std::uint32_t first, std::uint32_t last) {
        return entry_at(last).offset + entry_at(last).size - entry_at(first).offset;
    };
    const auto state_at = [&index, &state_of](std::uint32_t rank) { return state_of(index.tile_at(ByteRank{rank})); };

    // From the span [first, last], one tile at a time the given way, while the span stays within the
    // request's most and the next tile is neither GETTING nor RESIDENT: the wanted tiles passed and the farthest
    // of them. With many requests in flight the first FREE tile ends the run; past it the walk only looks for
    // another read waiting.
    const auto reach = [&index, &bytes, &state_at, request_bytes, in_flight](Toward toward, std::uint32_t first,
                                                                              std::uint32_t last) {
        detail::Reach found {.farthest = toward == Toward::START ? first : last};
        std::uint32_t next = found.farthest;
        bool past_run = false;
        while (toward == Toward::START ? next > 0 : next + 1 < index.encoded()) {
            next = toward == Toward::START ? next - 1 : next + 1;
            const Iris::File::Size spanned = toward == Toward::START ? bytes(next, last) : bytes(first, next);
            if (spanned > request_bytes) break;
            const TileState state = state_at(next);
            if (state == TileState::RESIDENT) break;
            found.others = state == TileState::GETTING || (past_run && state == TileState::WANTED);
            if (found.others) break;
            if (past_run) continue;
            if (state == TileState::FREE) past_run = in_flight == RequestsInFlight::MANY;
            if (state == TileState::WANTED) found = {.wanted = found.wanted + 1, .farthest = next};
        }
        return found;
    };

    const std::uint32_t at = static_cast<std::uint32_t>(popped);
    const detail::Reach start = reach(Toward::START, at, at);
    const detail::Reach end   = reach(Toward::END, at, at);
    // More wanted tiles decide; then the nearer farthest tile, its side the more concentrated; then the end.
    const bool to_end = start.wanted != end.wanted ? end.wanted > start.wanted
                                                   : bytes(at, end.farthest) <= bytes(start.farthest, at);
    std::uint32_t first = to_end ? at : start.farthest;
    std::uint32_t last  = to_end ? end.farthest : at;
    // The other side, in what the request has left.
    if (to_end) first = reach(Toward::START, first, last).farthest;
    else        last  = reach(Toward::END, first, last).farthest;
    // Short of the least request: the free tiles beside the span, the chosen side first, as far as the
    // least and no farther than the walk goes (the request's most, a GETTING or RESIDENT tile).
    const auto pad = [&index, &bytes, &state_at, request_size, &first, &last](Toward toward) {
        while (bytes(first, last) < request_size.least && (toward == Toward::START ? first > 0 : last + 1 < index.encoded())) {
            const std::uint32_t next = toward == Toward::START ? first - 1 : last + 1;
            const TileState state = state_at(next);
            const Iris::File::Size spanned = toward == Toward::START ? bytes(next, last) : bytes(first, next);
            if (spanned > request_size.most || state == TileState::GETTING || state == TileState::RESIDENT) return;
            if (toward == Toward::START) first = next;
            else                         last  = next;
        }
    };
    // With many requests in flight, only a lone read is padded: nothing wanted beside it, and no read
    // waiting beyond its run on either side.
    const bool lone = start.wanted == 0 && end.wanted == 0 && !start.others && !end.others;
    if (in_flight == RequestsInFlight::ONE || lone) {
        pad(to_end ? Toward::END : Toward::START);
        pad(to_end ? Toward::START : Toward::END);
    }
    return {.first = ByteRank{first}, .end = ByteRank{last + 1}, .offset = entry_at(first).offset, .size = bytes(first, last)};
}
} // namespace IrisSlide
#endif /* IrisSlideFetchPlan_hpp */
