//
//  IrisSlidePhantomPriv.hpp
//  Iris
//
//  The cache behind a remote slide, IrisSlideRemote.hpp (ARCHITECTURE D13, PhantomSlide_20), here called its
//  phantom, a local stand-in for the whole file: one arena holding
//  both of its layers. The remote file's structure is cached at the file's own offsets, [0, file
//  size), as the network function landed it, so IFE's Parser lifts it in place; its tile entries are set to
//  NULL_TILE there, since the tiles' bytes land elsewhere. Past it lies the phantom's own tile table
//  (one state word per tile), and past the table's bound IFE's Builder claims each request's tiles,
//  sequentially, as fetches reserve them. The remote tile entries are kept as the reference upstream.
//
#ifndef IrisSlidePhantomPriv_hpp
#define IrisSlidePhantomPriv_hpp
#include <atomic>
#include <exception>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "IrisSlidePriv.hpp"
#include "IrisSlideRemote.hpp"
#include "IrisSlideByteOrderIndex.hpp"
#include "IrisSlideFetchPlan.hpp"
#include "IrisMemory.hpp"

namespace IrisSlide {
/// What the library holds a remote slide's cache by; callers hold the Slide.
using Phantom = detail::Remote;

// RTM Phantom_11
/// @p source as every message names it: up to its first `?` or `#`, since a URL's query or fragment may carry
/// a signed URL's token or a case identifier, and a caller shows these messages (decided 2026-12-10).
inline std::string shown_source(std::string_view source)
{
    return std::string(source.substr(0, source.find_first_of("?#")));
}

// RTM Phantom_06
/// What the phantom holds of one tile, for Slide_t's reads: its stream in the arena and its focal
/// planes once landed; a tile not encoded is resident with no stream and no planes.
struct PhantomTile {
    std::span<const Iris::BYTE> stream;
    std::uint16_t               planes   = 0;
    bool                        resident = false;
};

class Phantom_t {
public:
    /// The cache for @p info, which detail::create_remote has checked: nothing read, and no arena until the
    /// header arrives and gives the file's size.
    explicit Phantom_t(const RemoteSlideOpenInfo& info);
    Phantom_t(const Phantom_t&) = delete;
    Phantom_t& operator= (const Phantom_t&) = delete;

    /// The next request into @p request, its completion holding @p self; left empty when nothing is
    /// wanted. Throws ResultFailure with the phantom's refusal, or for an arena too full.
    void next(const Phantom& self, FetchRequest& request);
    /// Lands @p request, whose bytes the network function wrote or failed to (@p fetched). Throws
    /// ResultFailure when they are refused.
    void complete(const detail::Request& request, const Iris::Result& fetched);
    /// Lands each tile of @p request whose bytes lie within the first @p received, moving its cursor
    /// (FetchCompletion::on_received). Throws ResultFailure for a count that falls or passes the
    /// request's size, and for a tile frame refused, that tile wanted again.
    void receive(detail::Request& request, Iris::File::Size received);
    /// Appends to @p tiles every tile landed since the last call (RemoteSlideOpenInfo::keep_retrieved_tile_indices).
    void take_received(std::vector<RemoteTile>& tiles);
    /// Wants @p tiles as of a new view, then appends to @p released every tile let go since the last call
    /// (want_tiles). Throws ResultFailure naming a tile the slide does not have, before anything changes.
    void want(std::span<const RemoteTile> tiles, std::vector<RemoteTile>& released);
    /// The Slide once the structure has landed, sharing @p self; null before. Throws the refusal.
    [[nodiscard]] Slide slide(const Phantom& self);
    /// Waits while an opening request is in flight; then throws ResultFailure with the network function's
    /// failure when that request failed, or the refusal, and otherwise gives slide(self) into @p slide.
    void await_opening(const Phantom& self, Slide& slide);
    /// An exception of a type no landing names reached the boundary while @p request landed: an opening
    /// request refuses the slide, so its opener wakes; a request for tiles changes nothing.
    void abandon_opening(const detail::Request& request) noexcept;
    /// The tile at global index @p global, which Slide_t's reads have bounded: its stream once
    /// landed; otherwise not resident, and queued once.
    [[nodiscard]] PhantomTile tile(std::uint64_t global);
    /// RemoteSlideOpenInfo::source.
    [[nodiscard]] const std::string& source() const noexcept { return _source; }

private:
    /// How far the opening has come. Each request's stage is claimed by compare-and-swap, so one
    /// request at a time is in flight; a failed one returns to its WANTED stage.
    enum class Stage : std::uint8_t {
        HEADER_WANTED, HEADER_GETTING, STRUCTURE_WANTED, STRUCTURE_GETTING, OPEN, REFUSED,
    };
    /// What the structure's landing builds, once.
    struct Opened {
        Opened(std::vector<Iris::File::Abstraction::TileEntry>&& remote_tiles, Iris::File::Size request_most,
               std::span<std::uint64_t> state_words, const Context& context, const Iris::File::Parser& parser,
               Phantom_t* phantom);
        const std::vector<Iris::File::Abstraction::TileEntry> remote;   ///< the file's tile table, global order
        const ByteOrderIndex                                  index;    ///< those tiles by file offset
        const std::span<std::uint64_t>                        states;   ///< one state word per tile, in the arena
        Slide_t                                               slide;    ///< reads the cached structure, tiles from here
    };

    void request_opening(const Phantom& self, Stage wanted, Stage getting, detail::Request::Kind kind, ByteRange range,
                         FetchRequest& request);
    void request_tiles(const Phantom& self, FetchRequest& request);
    [[nodiscard]] bool request_retry(const Phantom& self, FetchRequest& request);
    void hand_out(const Phantom& self, const detail::Request& record, FetchRequest& request);
    void retry(const detail::Request& request, std::uint32_t first, std::uint32_t end);
    [[nodiscard]] ByteRange span_of(std::uint32_t first, std::uint32_t end) const;
    void land_opening(const Iris::Result& fetched, Stage retry, void (Phantom_t::*land)());
    void land_header();
    /// Reserves the arena for a file of @p file_size bytes, the header's FILE_SIZE, copies the header and
    /// summary into it and starts the Builder past the cache's tile table. Throws ResultFailure for a size
    /// shorter than a header and summary, or a cache past what this build addresses.
    void reserve_cache(Iris::File::Size file_size);
    [[nodiscard]] Iris::File::Offset first_in_summary(const Iris::File::blocks::FILE_SUMMARY& summary, Iris::File::Size opening) const;
    [[nodiscard]] Iris::File::Offset first_in_header(const Iris::File::blocks::FILE_HEADER& header) const;
    void land_structure();
    void land_tiles(const detail::Request& request, const Iris::Result& fetched);
    [[nodiscard]] bool land_tile(const detail::Request& request, std::uint32_t rank, Iris::Result& outcome);
    [[nodiscard]] bool is_received(const detail::Request& request, std::uint32_t rank) const;
    void refuse(const Iris::Result& refusal) noexcept;
    /// @p result copied into @p into (lost_refusal when it cannot be), then @p stage published, so an
    /// opener waiting on the stage wakes whatever the copy did.
    void settle(Iris::Result& into, const Iris::Result& result, Stage stage) noexcept;
    /// Whether @p result was copied into @p into; false when its message could not be.
    [[nodiscard]] static bool copy_result(Iris::Result& into, const Iris::Result& result) noexcept;
    /// The refusal naming @p why, or lost_refusal when its text cannot be made.
    [[nodiscard]] Iris::Result refusal_or_lost(const char* why) const noexcept;
    /// A refusal made without allocating, for when its message cannot be.
    [[nodiscard]] static Iris::Result lost_refusal() noexcept;

    /// Stores @p stage and wakes an opener waiting on the one before (await_opening).
    void publish(Stage stage) noexcept;
    [[nodiscard]] Iris::Result refusal(SlideError code, const std::string& why) const;
    [[nodiscard]] Iris::Result ife_refusal(Iris::File::FileError code, const std::string& why) const;
    [[nodiscard]] Iris::Result check_refusal(const Iris::File::blocks::Status& status, const std::string& block) const;
    void want_again(std::uint32_t first, std::uint32_t end);
    /// Wants @p tile as of @p view: a FREE tile becomes WANTED and is queued, a WANTED tile of an earlier view
    /// is moved to @p view, and any other is left as it is.
    void want_tile(Iris::TileIndex tile, std::uint64_t view);
    /// Lets @p tile go when it is WANTED as of a view before the latest: FREE again, and kept for want_tiles'
    /// report. Whether it was let go.
    [[nodiscard]] bool let_go(Iris::TileIndex tile);
    /// Which states a claim takes a tile from: a popped tile only from WANTED, since a FREE one was let go after
    /// it was queued; a tile beside it, which a request carries as part of its run or its padding, from either.
    enum class Claim : std::uint8_t { WANTED, WANTED_OR_FREE };
    [[nodiscard]] bool claim(Iris::TileIndex tile, std::uint64_t identity, Claim from) noexcept;
    /// Global tile index of @p tile. Throws ResultFailure naming a layer or tile the slide does not have.
    [[nodiscard]] Iris::TileIndex global_of(const RemoteTile& tile) const;
    [[nodiscard]] std::uint64_t landed_word(const detail::Request& request, Iris::TileIndex tile, Iris::Result& outcome) const;
    [[nodiscard]] std::uint16_t layer_planes(Iris::TileIndex tile) const;
    [[nodiscard]] RemoteTile place_of(Iris::TileIndex tile) const;
    [[nodiscard]] std::span<std::byte> destination(Iris::File::Offset at, Iris::File::Size size) const noexcept;
    [[nodiscard]] RequestBytes request_size() const noexcept;
    void time_request(const detail::Request& request) noexcept;

    const Context              _context;
    const std::string          _source;     ///< RemoteSlideOpenInfo::source
    Iris::File::Size           _file_size = 0;   ///< the header's FILE_SIZE, written before STRUCTURE_WANTED is published
    const Iris::File::Size     _capacity;   ///< RemoteSlideOpenInfo::capacity
    const bool                 _keep_retrieved_tile_indices;   ///< RemoteSlideOpenInfo::keep_retrieved_tile_indices
    const std::optional<RequestBytes> _request_size;   ///< RemoteSlideOpenInfo::request_size: fixed, or empty to size each from the link
    /// The opening's first request, the header and summary, before the file's size is known.
    std::vector<std::byte>     _opening;
    Iris::Memory               _arena;      ///< reserved once the header gives the file's size, before STRUCTURE_WANTED is published
    Iris::File::Builder        _builder;    ///< claims past the cached structure: the tile table, then each request's tiles
    std::atomic<Stage>         _stage {Stage::HEADER_WANTED};
    ByteRange                  _structure;  ///< written before STRUCTURE_WANTED is published
    Iris::File::Offset         _cached_from = 0;   ///< where the cached structure begins; the opening's completions alone write it
    Iris::Result               _refusal;    ///< written before REFUSED is published
    /// The failure of the last opening request, written before its WANTED stage is published again and
    /// taken by await_opening, so the opener returns it.
    Iris::Result               _opening_failure = Iris::Result::success();
    std::optional<Opened>      _opened;     ///< emplaced before OPEN is published
    Iris::FIFO::Queue<Iris::TileIndex> _wanted;     ///< tiles reads and want_tiles wanted, oldest first
    /// The latest view want_tiles named: a WANTED tile's state word carries the view it is wanted in, and one
    /// wanted in an earlier view is let go when a fetch pops it. 0 until want_tiles is first called.
    std::atomic<std::uint64_t> _view {0};
    /// Tiles let go and not yet reported, in the order they were: pushed by the fetch that popped them, taken by
    /// want_tiles on the caller's thread.
    Iris::FIFO::Queue<RemoteTile>      _released;
    /// Runs of a failed request's tiles not landed, each asked for again into the arena bytes its request
    /// reserved, before any wanted tile: they stay GETTING under the request's identity, so no other
    /// fetch claims them, and a retry needs no new room (decided 2026-12-08).
    Iris::FIFO::Queue<detail::Request> _retries;
    /// Tiles landed and not yet drained, in the order they landed: pushed on the network function's thread,
    /// taken on the caller's (drain_on_received_callbacks). Filled only for RemoteSlideOpenInfo::keep_retrieved_tile_indices.
    Iris::FIFO::Queue<RemoteTile>    _received;
    std::atomic<std::uint64_t> _fetches {0};        ///< the last request identity handed out
    /// The link as the landed requests measured it: the fewest nanoseconds one took from hand-out to
    /// completion, and the most bytes per second one moved. Each only falls or only rises, by
    /// compare-and-swap, and is read relaxed: a request sized from a value a moment old is as good.
    std::atomic<std::uint64_t> _quickest {std::numeric_limits<std::uint64_t>::max()};
    std::atomic<std::uint64_t> _rate {0};
};
} // namespace IrisSlide
#endif /* IrisSlidePhantomPriv_hpp */
