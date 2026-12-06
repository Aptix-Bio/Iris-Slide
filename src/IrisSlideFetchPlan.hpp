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
/// or a landed one already holds its bytes.
enum class TileState : std::uint8_t {
    FREE,     ///< no view wants it and no fetch holds it
    WANTED,   ///< a view wants it and no fetch holds it
    HELD,     ///< claimed by a fetch in flight, or landed
};

/// Reads a tile's state without throwing; the planner, which is `noexcept`, calls it for the tiles
/// near the popped one.
template <class F>
concept TileStateOf = std::is_nothrow_invocable_v<const F&, Iris::TileIndex> &&
                      std::same_as<std::invoke_result_t<const F&, Iris::TileIndex>, TileState>;

/// One planned range request: the ranks it covers and the file bytes it spans.
struct FetchSpan {
    ByteRank           first {};   ///< its first tile's rank
    ByteRank           end {};     ///< one past its last tile's rank
    Iris::File::Offset offset = 0; ///< the file offset of its first byte
    Iris::File::Size   size = 0;   ///< its span in bytes
};

// RTM Phantom_04
/// Plans the fetch for the tile at @p popped, which the caller has taken from the pending queue.
///
/// Each side of the tile, toward the start of the file and toward its end, is read as far as
/// @p window_bytes reaches from the popped tile, stopping before a HELD tile so no fetch spans bytes
/// another holds. The side with more WANTED tiles in reach is chosen; on a tie, the side whose
/// farthest wanted tile is nearer, its wanted tiles being more concentrated; on a tie again, the end
/// of the file. The span runs from the popped tile to the chosen side's farthest wanted tile, then
/// takes the other side's wanted tiles that still fit in the window. It ends at wanted tiles, so a
/// lone wanted tile keeps its exact range. Leaves do not bound it: the byte-order index runs across
/// them.
///
/// @p tiles are IFE's tile entries in global tile index order, those @p index was built from;
/// @p popped is below `index.encoded()`.
template <TileStateOf StateOf>
[[nodiscard]] FetchSpan plan_fetch(const ByteOrderIndex& index, std::span<const Iris::File::Abstraction::TileEntry> tiles,
                                   ByteRank popped, Iris::File::Size window_bytes, const StateOf& state_of) noexcept;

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
FetchSpan plan_fetch(const ByteOrderIndex& index, std::span<const Iris::File::Abstraction::TileEntry> tiles,
                     ByteRank popped, Iris::File::Size window_bytes, const StateOf& state_of) noexcept
{
    using detail::Toward;
    const auto entry_at = [&index, tiles](std::uint32_t rank) -> const Iris::File::Abstraction::TileEntry& {
        return tiles[index.tile_at(ByteRank{rank})];
    };
    const auto bytes = [&entry_at](std::uint32_t first, std::uint32_t last) {
        return entry_at(last).offset + entry_at(last).size - entry_at(first).offset;
    };
    const auto state_at = [&index, &state_of](std::uint32_t rank) { return state_of(index.tile_at(ByteRank{rank})); };

    // From the span [first, last], one tile at a time the given way, while the span stays within the
    // window and the next tile is not held: the wanted tiles passed and the farthest of them.
    const auto reach = [&index, &bytes, &state_at, window_bytes](Toward toward, std::uint32_t first, std::uint32_t last) {
        detail::Reach found {.farthest = toward == Toward::START ? first : last};
        std::uint32_t next = found.farthest;
        while (toward == Toward::START ? next > 0 : next + 1 < index.encoded()) {
            next = toward == Toward::START ? next - 1 : next + 1;
            const Iris::File::Size spanned = toward == Toward::START ? bytes(next, last) : bytes(first, next);
            if (spanned > window_bytes || state_at(next) == TileState::HELD) break;
            if (state_at(next) == TileState::WANTED) found = {.wanted = found.wanted + 1, .farthest = next};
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
    return {.first = ByteRank{first}, .end = ByteRank{last + 1}, .offset = entry_at(first).offset, .size = bytes(first, last)};
}
} // namespace IrisSlide
#endif /* IrisSlideFetchPlan_hpp */
