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

/// The bytes one range request may span: at least `least`, so a request is not spent on one small tile
/// when free tiles lie beside it, and at most `most`, the connection's window. Both in bytes; `least`
/// at most `most`.
struct WindowBytes {
    Iris::File::Size least = 0;
    Iris::File::Size most  = 0;
};

// RTM Phantom_04
/// Plans the fetch for the tile at @p popped, which the caller has taken from the pending queue.
///
/// Each side of the tile, toward the start of the file and toward its end, is read as far as the window's most
/// (@p window) reaches from the popped tile, stopping before a GETTING or RESIDENT tile so no fetch spans bytes
/// another fetch is getting or the phantom already has: a span is one run of tiles still to fetch. The side
/// with more WANTED tiles in reach is chosen; on a tie, the side whose farthest wanted tile is nearer, its
/// wanted tiles being more concentrated; on a tie again, the end of the file. The span runs from the popped
/// tile to the chosen side's farthest wanted tile, then takes the other side's wanted tiles that still fit in
/// the window. A span shorter than the window's least then takes the free tiles beside it, the chosen side
/// first, until it reaches the least or the walk would stop, so one round trip is not spent on one small tile.
/// Leaves do not bound it: the byte-order index runs across them.
///
/// @p tiles are IFE's tile entries in global tile index order, those @p index was built from;
/// @p popped is below `index.encoded()`.
template <TileStateOf StateOf>
[[nodiscard]] RankSpan plan_fetch(const ByteOrderIndex& index, std::span<const Iris::File::Abstraction::TileEntry> tiles,
                                   ByteRank popped, WindowBytes window, const StateOf& state_of) noexcept;

// ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~ //
// MARK: - Implementation
// ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~ //

namespace detail {
/// A direction in the file from the span planned so far.
enum class Toward : std::uint8_t { START, END };
/// What lies one way within the window: the wanted tiles in reach and the rank of the farthest.
struct Reach {
    std::uint32_t wanted   = 0;
    std::uint32_t farthest = 0;
};
} // namespace detail

template <TileStateOf StateOf>
RankSpan plan_fetch(const ByteOrderIndex& index, std::span<const Iris::File::Abstraction::TileEntry> tiles,
                     ByteRank popped, WindowBytes window, const StateOf& state_of) noexcept
{
    const Iris::File::Size window_bytes = window.most;
    using detail::Toward;
    const auto entry_at = [&index, tiles](std::uint32_t rank) -> const Iris::File::Abstraction::TileEntry& {
        return tiles[index.tile_at(ByteRank{rank})];
    };
    const auto bytes = [&entry_at](std::uint32_t first, std::uint32_t last) {
        return entry_at(last).offset + entry_at(last).size - entry_at(first).offset;
    };
    const auto state_at = [&index, &state_of](std::uint32_t rank) { return state_of(index.tile_at(ByteRank{rank})); };

    // From the span [first, last], one tile at a time the given way, while the span stays within the
    // window and the next tile is neither GETTING nor RESIDENT: the wanted tiles passed and the farthest
    // of them.
    const auto reach = [&index, &bytes, &state_at, window_bytes](Toward toward, std::uint32_t first, std::uint32_t last) {
        detail::Reach found {.farthest = toward == Toward::START ? first : last};
        std::uint32_t next = found.farthest;
        while (toward == Toward::START ? next > 0 : next + 1 < index.encoded()) {
            next = toward == Toward::START ? next - 1 : next + 1;
            const Iris::File::Size spanned = toward == Toward::START ? bytes(next, last) : bytes(first, next);
            if (spanned > window_bytes) break;
            const TileState state = state_at(next);
            if (state == TileState::GETTING || state == TileState::RESIDENT) break;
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
    // The other side, in what the window has left.
    if (to_end) first = reach(Toward::START, first, last).farthest;
    else        last  = reach(Toward::END, first, last).farthest;
    // Short of the least window: the free tiles beside the span, the chosen side first, as far as the
    // least window and no farther than the walk goes (the window's most, a GETTING or RESIDENT tile).
    const auto pad = [&index, &bytes, &state_at, window, &first, &last](Toward toward) {
        while (bytes(first, last) < window.least && (toward == Toward::START ? first > 0 : last + 1 < index.encoded())) {
            const std::uint32_t next = toward == Toward::START ? first - 1 : last + 1;
            const TileState state = state_at(next);
            const Iris::File::Size spanned = toward == Toward::START ? bytes(next, last) : bytes(first, next);
            if (spanned > window.most || state == TileState::GETTING || state == TileState::RESIDENT) return;
            if (toward == Toward::START) first = next;
            else                         last  = next;
        }
    };
    pad(to_end ? Toward::END : Toward::START);
    pad(to_end ? Toward::START : Toward::END);
    return {.first = ByteRank{first}, .end = ByteRank{last + 1}, .offset = entry_at(first).offset, .size = bytes(first, last)};
}
} // namespace IrisSlide
#endif /* IrisSlideFetchPlan_hpp */
