// RTM Phantom_04
// FetchMissing_20.4 (ARCHITECTURE D13): the span one range request fetches for a tile popped from
// the pending queue. The tiles here are built directly: twenty 10-byte streams back to back, their
// tile indices shuffled against their file order as an encoder's threads leave them, so a rank is
// never the tile index it holds.
#include <algorithm>
#include <array>
#include <cstdint>
#include <numeric>
#include <random>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "IrisSlideFetchPlan.hpp"

namespace {
using IrisSlide::ByteRank;
using IrisSlide::TileState;

constexpr std::uint32_t STREAMS = 20;
constexpr std::uint32_t STREAM = 10;           // bytes per stream
constexpr std::uint64_t FIRST_BYTE = 1000;     // where the first stream starts
constexpr std::uint64_t LEAF_BYTES = 30;       // leaves of three streams
constexpr std::uint64_t REQUEST = 60;          // a fetch of at most six streams
constexpr std::uint64_t LEAST = 30;            // and at least three, where free streams allow
constexpr std::uint32_t POPPED = 10;           // the tile taken from the queue: the 11th stream
constexpr std::uint32_t SEED = 20261206;

/// Twenty streams in file order, each held by a tile whose index is shuffled.
struct Slide {
    std::vector<Iris::File::Abstraction::TileEntry> tiles;
    std::array<Iris::TileIndex, STREAMS>            at_slot {};   ///< the tile whose stream is k-th in the file
    std::vector<TileState>                          states;

    Slide() : tiles(STREAMS), states(STREAMS, TileState::FREE)
    {
        std::array<std::uint32_t, STREAMS> order {};
        std::iota(order.begin(), order.end(), 0U);
        std::shuffle(order.begin(), order.end(), std::mt19937(SEED));
        for (std::uint32_t slot = 0; slot < STREAMS; ++slot) {
            at_slot[slot] = order[slot];
            tiles[order[slot]] = {.offset = FIRST_BYTE + std::uint64_t{slot} * STREAM, .size = STREAM};
        }
    }
    void set(std::uint32_t slot, TileState state) { states[at_slot[slot]] = state; }
    auto state_of() const
    {
        return [this](Iris::TileIndex tile) noexcept { return states[tile]; };
    }
};

/// The plan for the popped stream, its tile marked WANTED as a popped tile is, with at least @p least
/// bytes and at most REQUEST, for a transport carrying @p in_flight requests at once; one stream's least,
/// the default, asks for no padding.
IrisSlide::RankSpan plan(Slide& slide, const IrisSlide::ByteOrderIndex& index, std::uint64_t least = STREAM,
                         IrisSlide::RequestsInFlight in_flight = IrisSlide::RequestsInFlight::ONE)
{
    slide.set(POPPED, TileState::WANTED);
    return IrisSlide::plan_fetch(index, slide.tiles, index.rank_of(slide.at_slot[POPPED]), {.least = least, .most = REQUEST},
                                 in_flight, slide.state_of());
}

/// The file offset of the stream at @p slot, and one past the last byte of the stream at @p slot.
constexpr std::uint64_t start_of(std::uint32_t slot) { return FIRST_BYTE + std::uint64_t{slot} * STREAM; }
constexpr std::uint64_t end_of(std::uint32_t slot) { return start_of(slot) + STREAM; }
} // namespace

TEST_CASE("With a least request of one stream, a lone wanted tile is fetched at its exact range", "[Phantom_04]")
{
    Slide slide;
    const IrisSlide::ByteOrderIndex index(slide.tiles, LEAF_BYTES);
    const IrisSlide::RankSpan span = plan(slide, index);
    CHECK(span.offset == start_of(POPPED));
    CHECK(span.size == STREAM);
    CHECK(static_cast<std::uint32_t>(span.end) - static_cast<std::uint32_t>(span.first) == 1);
}

TEST_CASE("The side holding more wanted tiles within the request's most sizes the fetch", "[Phantom_04]")
{
    // Toward the start of the file: streams 6 and 7 wanted. Toward the end: stream 13. Taking the end
    // first would reach 13 and leave too little room in the request for 6 and 7.
    Slide slide;
    slide.set(6, TileState::WANTED);
    slide.set(7, TileState::WANTED);
    slide.set(13, TileState::WANTED);
    const IrisSlide::ByteOrderIndex index(slide.tiles, LEAF_BYTES);
    const IrisSlide::RankSpan span = plan(slide, index);
    CHECK(span.offset == start_of(6));
    CHECK(span.offset + span.size == end_of(POPPED));
    CHECK(static_cast<std::uint32_t>(span.end) - static_cast<std::uint32_t>(span.first) == POPPED - 6 + 1);
}

TEST_CASE("After the chosen side, the other side's wanted tiles that still fit join the fetch", "[Phantom_04]")
{
    // Streams 8 and 9 wanted before the popped one, 11 after: the start side is chosen and leaves
    // room for 11.
    Slide slide;
    slide.set(8, TileState::WANTED);
    slide.set(9, TileState::WANTED);
    slide.set(11, TileState::WANTED);
    const IrisSlide::ByteOrderIndex index(slide.tiles, LEAF_BYTES);
    const IrisSlide::RankSpan span = plan(slide, index);
    CHECK(span.offset == start_of(8));
    CHECK(span.offset + span.size == end_of(11));
}

TEST_CASE("On a tie, the side whose wanted tiles lie nearer is chosen", "[Phantom_04]")
{
    // One wanted stream each way: 6 lies 40 bytes before the popped stream, 12 lies 20 bytes after.
    Slide slide;
    slide.set(6, TileState::WANTED);
    slide.set(12, TileState::WANTED);
    const IrisSlide::ByteOrderIndex index(slide.tiles, LEAF_BYTES);
    const IrisSlide::RankSpan span = plan(slide, index);
    CHECK(span.offset == start_of(POPPED));
    CHECK(span.offset + span.size == end_of(12));
}

TEST_CASE("A fetch never spans a tile another fetch holds", "[Phantom_04]")
{
    // Streams 6 and 7 are wanted, but stream 8 is held by a fetch in flight, so they are out of reach
    // and the one wanted stream after the popped one decides.
    Slide slide;
    slide.set(6, TileState::WANTED);
    slide.set(7, TileState::WANTED);
    slide.set(8, TileState::GETTING);
    slide.set(11, TileState::WANTED);
    const IrisSlide::ByteOrderIndex index(slide.tiles, LEAF_BYTES);
    const IrisSlide::RankSpan span = plan(slide, index);
    CHECK(span.offset == start_of(POPPED));
    CHECK(span.offset + span.size == end_of(11));
    CHECK(span.offset > start_of(8));
}

TEST_CASE("A fetch runs across a leaf boundary to the wanted tiles beyond it", "[Phantom_04]")
{
    // Leaves of three streams put the popped stream in the leaf of streams 9 to 11 and streams 12
    // and 13 in the next.
    Slide slide;
    slide.set(12, TileState::WANTED);
    slide.set(13, TileState::WANTED);
    const IrisSlide::ByteOrderIndex index(slide.tiles, LEAF_BYTES);
    const IrisSlide::RankSpan span = plan(slide, index);
    CHECK(span.offset == start_of(POPPED));
    CHECK(span.offset + span.size == end_of(13));
    CHECK(index.leaf_of(span.first) != index.leaf_of(ByteRank{static_cast<std::uint32_t>(span.end) - 1}));
}

TEST_CASE("On a tie in count and in distance, the end of the file is chosen", "[Phantom_04]")
{
    // One wanted stream each way, each 40 bytes beyond the popped one, and the request holds only one
    // of them with it: the tie goes to the end of the file, and the start side's stream is left out.
    Slide slide;
    slide.set(6, TileState::WANTED);
    slide.set(14, TileState::WANTED);
    const IrisSlide::ByteOrderIndex index(slide.tiles, LEAF_BYTES);
    const IrisSlide::RankSpan span = plan(slide, index);
    CHECK(span.offset == start_of(POPPED));
    CHECK(span.offset + span.size == end_of(14));
}

TEST_CASE("A fetch never spans a tile that is already resident", "[Phantom_04]")
{
    // Stream 12 has landed, and stream 13 is wanted beyond it. A span running across 12 would fetch
    // bytes the phantom already holds, so the walk stops at 12 and the popped stream keeps its exact range.
    Slide slide;
    slide.set(12, TileState::RESIDENT);
    slide.set(13, TileState::WANTED);
    const IrisSlide::ByteOrderIndex index(slide.tiles, LEAF_BYTES);
    const IrisSlide::RankSpan span = plan(slide, index);
    CHECK(span.offset == start_of(POPPED));
    CHECK(span.offset + span.size == end_of(POPPED));
    CHECK(span.offset + span.size <= start_of(12));
}

TEST_CASE("A lone wanted tile is padded to the least request over the free tiles beside it", "[Phantom_04]")
{
    // One round trip costs the same for 10 bytes or 30, so a request takes free neighbours up to the
    // least request: with nothing wanted on either side, the end of the file first, as on a tie.
    Slide slide;
    const IrisSlide::ByteOrderIndex index(slide.tiles, LEAF_BYTES);
    const IrisSlide::RankSpan span = plan(slide, index, LEAST);
    CHECK(span.offset == start_of(POPPED));
    CHECK(span.offset + span.size == end_of(POPPED + 2));
}

TEST_CASE("Padding stops before a resident or held tile and goes on toward the other side", "[Phantom_04]")
{
    Slide resident_after;
    resident_after.set(POPPED + 1, TileState::RESIDENT);
    const IrisSlide::ByteOrderIndex index(resident_after.tiles, LEAF_BYTES);
    const IrisSlide::RankSpan toward_start = plan(resident_after, index, LEAST);
    CHECK(toward_start.offset == start_of(POPPED - 2));
    CHECK(toward_start.offset + toward_start.size == end_of(POPPED));

    // Held before and resident after: the popped stream alone, short of the least request, since
    // every byte beside it is another fetch's.
    Slide boxed_in;
    boxed_in.set(POPPED + 1, TileState::RESIDENT);
    boxed_in.set(POPPED - 1, TileState::GETTING);
    const IrisSlide::RankSpan alone = plan(boxed_in, index, LEAST);
    CHECK(alone.offset == start_of(POPPED));
    CHECK(alone.size == STREAM);
}

TEST_CASE("With many requests in flight, a request stops at the first tile no read wants", "[Phantom_04]")
{
    // Streams 10 and 12 wanted, 11 between them free. A transport carrying one request at a time takes
    // 10 to 12 in one round trip; one carrying many sends 12 in a request of its own at the same time,
    // so 11's bytes are not moved.
    Slide slide;
    slide.set(12, TileState::WANTED);
    const IrisSlide::ByteOrderIndex index(slide.tiles, LEAF_BYTES);
    const IrisSlide::RankSpan one = plan(slide, index, STREAM, IrisSlide::RequestsInFlight::ONE);
    CHECK(one.offset + one.size == end_of(12));
    const IrisSlide::RankSpan many = plan(slide, index, STREAM, IrisSlide::RequestsInFlight::MANY);
    CHECK(many.offset == start_of(POPPED));
    CHECK(many.offset + many.size == end_of(POPPED));
}

TEST_CASE("With many requests in flight, a run of wanted tiles is one request, cut at the first free tile", "[Phantom_04]")
{
    // Streams 9 to 11 wanted, 12 free, 13 wanted: the run 9 to 11 is the request.
    Slide slide;
    slide.set(9, TileState::WANTED);
    slide.set(11, TileState::WANTED);
    slide.set(13, TileState::WANTED);
    const IrisSlide::ByteOrderIndex index(slide.tiles, LEAF_BYTES);
    const IrisSlide::RankSpan span = plan(slide, index, STREAM, IrisSlide::RequestsInFlight::MANY);
    CHECK(span.offset == start_of(9));
    CHECK(span.offset + span.size == end_of(11));
}

TEST_CASE("With many requests in flight, a request with a wanted tile past a free one is not padded", "[Phantom_04]")
{
    // The least is three streams, and stream 12 is wanted past the free 11: padding toward it would move
    // 11's bytes while 12's own request goes out together with this one, so the popped stream goes alone.
    Slide slide;
    slide.set(12, TileState::WANTED);
    const IrisSlide::ByteOrderIndex index(slide.tiles, LEAF_BYTES);
    const IrisSlide::RankSpan span = plan(slide, index, LEAST, IrisSlide::RequestsInFlight::MANY);
    CHECK(span.offset == start_of(POPPED));
    CHECK(span.offset + span.size == end_of(POPPED));
}

TEST_CASE("With many requests in flight, a lone wanted tile is padded to the least as with one", "[Phantom_04]")
{
    // Nothing else wanted or held within the most: a reader reading one tile at a time, whose next reads
    // the padding serves, plans as it does with one request in flight.
    Slide slide;
    const IrisSlide::ByteOrderIndex index(slide.tiles, LEAF_BYTES);
    const IrisSlide::RankSpan one = plan(slide, index, LEAST, IrisSlide::RequestsInFlight::ONE);
    Slide again;
    const IrisSlide::RankSpan many = plan(again, index, LEAST, IrisSlide::RequestsInFlight::MANY);
    CHECK(many.offset == one.offset);
    CHECK(many.size == one.size);
    CHECK(many.size == LEAST);
}

TEST_CASE("With many requests in flight, a tile another fetch is getting past a free one stops the padding toward the end",
          "[Phantom_04]")
{
    // Stream 12 is held by a request in flight, 11 free between: a read waits that way, so the popped stream
    // goes alone, where one request at a time pads with 11 and then toward the start.
    Slide slide;
    slide.set(12, TileState::GETTING);
    const IrisSlide::ByteOrderIndex index(slide.tiles, LEAF_BYTES);
    const IrisSlide::RankSpan one = plan(slide, index, LEAST, IrisSlide::RequestsInFlight::ONE);
    CHECK(one.size == LEAST);
    const IrisSlide::RankSpan many = plan(slide, index, LEAST, IrisSlide::RequestsInFlight::MANY);
    CHECK(many.offset == start_of(POPPED));
    CHECK(many.offset + many.size == end_of(POPPED));
}

TEST_CASE("With many requests in flight, a tile another fetch is getting past a free one stops the padding toward the start",
          "[Phantom_04]")
{
    Slide slide;
    slide.set(8, TileState::GETTING);
    const IrisSlide::ByteOrderIndex index(slide.tiles, LEAF_BYTES);
    const IrisSlide::RankSpan one = plan(slide, index, LEAST, IrisSlide::RequestsInFlight::ONE);
    CHECK(one.size == LEAST);
    const IrisSlide::RankSpan many = plan(slide, index, LEAST, IrisSlide::RequestsInFlight::MANY);
    CHECK(many.offset == start_of(POPPED));
    CHECK(many.offset + many.size == end_of(POPPED));
}
