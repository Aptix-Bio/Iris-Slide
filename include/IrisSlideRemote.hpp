/**
 * @file IrisSlideRemote.hpp
 * @brief A slide in an object store or on a network share, read as a local one is (ARCHITECTURE D13).
 * The library holds no network code: the caller brings a network function that reads a byte range of
 * the remote file into the memory the library names, and the library keeps what it reads in a local
 * cache of the file.
 *
 * RTM Phantom_01, Phantom_03, Phantom_04, Phantom_05, Phantom_06, Phantom_07, Phantom_09, Phantom_10, Phantom_11
 *
 * A remote read works in five steps:
 *  1. A read of a tile the cache does not hold yet queues the tile and returns at once, a success
 *     that says so (TileReadInfo::resident and TileGetInfo::resident false).
 *  2. fetch_tiles drains the queue, oldest first, using the file's structure, read when the slide opened; a queued tile
 *     the caller no longer wants (want_tiles) is let go instead, and the caller is told.
 *  3. It plans a request, one byte range around a run of queued tiles, sized from the link's measured
 *     bandwidth and round trip, and hands it to the network function.
 *  4. The network function writes the reply straight into the cache, saying how many bytes are in as
 *     they arrive (FetchCompletion::on_received); each tile is readable once its bytes are all in.
 *  5. drain_on_received_callbacks tells the caller, on its own thread, which tiles arrived.
 *
 * The network function follows an asynchronous I/O library's completion handlers (Boost.Asio's, for
 * one): it is given a FetchRequest naming a range of the remote file and the memory the bytes go to,
 * with a FetchCompletion that it calls once, from any thread, when the bytes are there or the read
 * failed. The slide keeps no network function, so one that holds the slide cannot keep it alive.
 *
 * @code
 *   const auto network_fn = [](IrisSlide::FetchRequest&& request) noexcept {
 *       http_get_range(request.source, request.range, request.destination, std::move(request.complete));
 *   };
 *   IrisSlide::Slide slide;
 *   IrisSlide::open_remote_slide({.source = url}, network_fn, slide);
 *   // ... reads queue the tiles they miss; then, on a fetch thread or once a frame:
 *   bool requested = true;
 *   while (requested) IrisSlide::fetch_tiles(slide, network_fn, requested);
 *   IrisSlide::drain_on_received_callbacks(slide, [](std::span<const IrisSlide::RemoteTile> tiles) noexcept {
 *       for (const auto& [layer, tile] : tiles) redraw(layer, tile);
 *   });
 * @endcode
 *
 * The Python binding brings its own network function behind open_remote_slide, whose reads wait for
 * their tiles. The full reference, with the states a tile passes through, is docs/remote_slides.md.
 */
#ifndef IrisSlideRemote_hpp
#define IrisSlideRemote_hpp
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "IFE_Primitives.hpp"   // Iris::File::Offset and Iris::File::Size, which ByteRange and the requests name
#include "IrisFileTypes.hpp"
#include "IrisSlideTypes.hpp"
#include "IrisTypes.hpp"

namespace IrisSlide {
/// The cache behind a remote slide, which a caller never names: the Slide holds it.
class Phantom_t;

// RTM Phantom_04
/// The bytes one request for tiles may span: at least `least`, so a request is not spent on one
/// small tile when free tiles lie beside it, and at most `most`, the bytes one connection carries in a request. Both in
/// bytes; `least` at most `most`.
struct RequestBytes {
    Iris::File::Size least = 0;
    Iris::File::Size most  = 0;
};
/// A request size taken from the link (RemoteSlideOpenInfo::request_size left empty): its least is the bytes the link
/// moves in about one round trip, twice the most bytes per second a request has moved times the
/// shortest time a request has taken, from hand-out to completion, kept between LINK_REQUEST_FLOOR and
/// LINK_REQUEST_CEILING; its most is LINK_REQUEST_SPREAD times its least. Each request that arrives updates
/// both measures, so on a link whose round trip outlasts its transfers each request spans about twice
/// the one before, until a request spends about as long in transfer as in waiting for its first byte
/// (decided 2026-12-07: the hosted test slide, 248 ms a request, took 29 requests and 8.1 s for a
/// 16 x 16-tile view at a fixed 64 to 256 KiB, and 2 requests and 1.9 s at 4 to 16 MiB).
constexpr Iris::File::Size LINK_REQUEST_FLOOR   = Iris::File::Size {64} << 10;
/// The most a request size taken from the link takes as its least: the bytes a link of 1 Gbit/s moves in
/// about 134 ms, so one request claims at most four times this of the cache on the fastest link.
constexpr Iris::File::Size LINK_REQUEST_CEILING = Iris::File::Size {16} << 20;
/// A request sized from the link takes wanted tiles up to this many times its least, so a view whose
/// tiles were all read before the fetch fills fewer, larger requests.
constexpr Iris::File::Size LINK_REQUEST_SPREAD  = 4;

/// A range of the remote file's bytes: `size` bytes from byte `offset`.
struct ByteRange {
    Iris::File::Offset offset = 0;
    Iris::File::Size   size   = 0;
    bool operator== (const ByteRange&) const = default;
};

// RTM Phantom_09, Phantom_10
/// A remote slide's tile as a reader names it: its layer and its tile within the layer. A tile that arrived
/// (drain_on_received_callbacks), one a caller still wants and one let go (want_tiles).
struct RemoteTile {
    std::uint32_t layer = 0;
    std::uint32_t tile  = 0;
    bool operator== (const RemoteTile&) const = default;
};

// RTM Phantom_01
/// What open_remote_slide needs: the remote file's name, and how the slide may spend requests and memory.
/// The file's length comes from its own header, in the first request, so nothing is asked of the store before.
struct RemoteSlideOpenInfo {
    Context          context   = nullptr;          ///< the codec context the slide decodes with; null makes one
    /// The remote file as the network function names it (a URL, an object key), handed back in every
    /// FetchRequest, so one network function serves every remote slide, and named in every refusal.
    std::string      source;
    /// The bytes one request for tiles may span, fixed; left empty, each request is sized from the
    /// link the requests have measured (LINK_REQUEST_FLOOR).
    std::optional<RequestBytes> request_size;
    /// The bytes the cache keeps for tiles; 0 keeps as many as the file holds. Every tile that arrives
    /// stays until the slide's last owner lets it go (D13). A request is held to the room left, so a
    /// full cache refuses only a wanted tile that does not fit.
    Iris::File::Size capacity  = 0;
    /// Whether the slide keeps the index of each tile that arrives for drain_on_received_callbacks;
    /// false, the default, keeps none, for a caller that never drains.
    bool keep_retrieved_tile_indices = false;
};

namespace detail {
/// What a request was for: the cache's own record, carried by its completion. A preamble, so the
/// completion holds it by value; the caller reads none of it.
struct Request {
    enum class Kind : std::uint8_t { HEADER, STRUCTURE, TILES };
    Kind               kind     = Kind::TILES;
    ByteRange          range    {};   ///< the file bytes asked for
    Iris::File::Offset at       = 0;  ///< where in the cache they go
    std::uint64_t      identity = 0;  ///< a request's: its tiles' state words carry it while it is in flight
    std::uint32_t      first    = 0;  ///< a request's tiles, by their place in file order: [first, end)
    std::uint32_t      end      = 0;
    /// When the request was handed out: a request sized from the link is measured from here.
    std::chrono::steady_clock::time_point sent {};
    std::uint32_t      next     = 0;  ///< a request's first tile not yet readable, in file order
    Iris::File::Size   received = 0;  ///< the bytes the network function has said are written, from the range's start
};
} // namespace detail

// RTM Phantom_05
/// The completion handler of one FetchRequest, move-only. The network function calls it once, from
/// any thread, after writing the request's range into its destination, with success, or with its own
/// failure when the range could not be read. It checks the bytes and makes them readable: the header's
/// completion finds the span of blocks to ask for next, the structure's opens the slide, and the
/// completion of a request for tiles checks each tile's frame and makes the tiles readable. A failed
/// request's tiles not yet readable are asked for again by a later fetch_tiles, before any other wanted
/// tile, into the cache bytes the request reserved, so a retry needs no new room. A completion destroyed
/// without being called completes as failed, so its range is asked for again; a second call is refused.
/// It holds the slide's cache, which lives while it does.
class FetchCompletion {
public:
    FetchCompletion() noexcept = default;
    FetchCompletion(FetchCompletion&& other) noexcept = default;
    IRIS_EXPORT FetchCompletion& operator= (FetchCompletion&& other) noexcept;
    FetchCompletion(const FetchCompletion&) = delete;
    FetchCompletion& operator= (const FetchCompletion&) = delete;
    IRIS_EXPORT ~FetchCompletion();

    /// Completes the request: @p fetched is the network function's Result. Returns what the check of
    /// the bytes found: success; @p fetched itself when it failed; when the bytes are refused, IFE's
    /// domain and code for a fault IFE's rules define (a block failing IFE's check, a tile entry or frame
    /// IFE's lift would refuse, the structure the lift refuses), as a local slide's open returns them
    /// (D12), and SlideError::REMOTE_VALIDATION_FAILED for the cache's own checks (the summary within the
    /// first request, a structure naming no block past it), each naming the block, field or tile and
    /// its value; the slide then refuses every later call with it, or for a request for tiles asks for
    /// its tiles again. REMOTE_FETCH_FAILED for a second call.
    [[nodiscard]] IRIS_EXPORT Iris::Result operator() (const Iris::Result& fetched) noexcept;
    // RTM Phantom_09
    /// Says that the first @p received bytes of the request's destination are written, as a network
    /// function reading the reply in pieces (Boost.Asio's async_read_some, Python's readinto1, a fetch()
    /// body's reader) learns it: every tile whose bytes all lie within them is checked now (each Z-stacked
    /// tile's frame) and readable from then on, before the rest of the request arrives. A network function
    /// may call it any number of times before the completion itself, from one thread at a time, each call
    /// after the bytes it names are written; one that never calls it makes every tile readable in the
    /// completion. It runs on the network function's thread and calls no caller code: the tiles that
    /// arrive are kept for drain_on_received_callbacks. Returns success; REMOTE_FETCH_FAILED naming both
    /// counts for @p received below an earlier one or past the request's size, which changes nothing, and
    /// for a completion already called; IFE's BAD_TILE_ENTRY naming the tile for a frame refused, that
    /// tile alone asked for again into its own bytes, as the completion refuses one (each frame is checked
    /// on its own, so a later tile whose frame passes is whole). The opening's requests accept it and
    /// complete whole.
    [[nodiscard]] IRIS_EXPORT Iris::Result on_received(Iris::File::Size received) noexcept;
    /// Whether this completion still has a request to complete.
    explicit operator bool () const noexcept { return _phantom != nullptr; }

private:
    friend class Phantom_t;
    FetchCompletion(std::shared_ptr<Phantom_t> phantom, const detail::Request& request) noexcept
        : _phantom(std::move(phantom)), _request(request) {}
    std::shared_ptr<Phantom_t> _phantom;   ///< the cache the request is for; empty once completed
    detail::Request            _request;   ///< which request, as the cache issued it
};

/// One range the slide asks the caller's network function for.
struct FetchRequest {
    std::string_view     source;        ///< RemoteSlideOpenInfo::source, valid while the request is
    ByteRange            range;         ///< the remote file's bytes to read
    std::span<std::byte> destination;   ///< exactly range.size bytes in the cache, to write them into
    std::uint32_t        tiles = 0;     ///< the encoded tiles a request carries, for the network function's own accounting; 0 for the opening's requests
    FetchCompletion      complete;      ///< called once when they are written, or the read failed
};

/// A network function: a callable taking a FetchRequest by value, that starts the read and returns. It
/// may complete the request before it returns or later on another thread, and throws nothing.
template <class F>
concept NetworkFn = std::is_nothrow_invocable_v<F&, FetchRequest&&>;

// RTM Phantom_09
/// A caller's callback for the tiles that arrived: given them as one span, it throws nothing.
template <class F>
concept OnTilesReceived = std::is_nothrow_invocable_v<F&, std::span<const RemoteTile>>;

// RTM Phantom_01
/// Opens the remote slide @p info names into @p slide, reading its structure through @p network_fn: the
/// file header and IFE's file summary after it first, then the span of blocks the summary names (for a
/// slide written without the summary, the span from the tile table and then the blocks it names below it),
/// one request at a time, waiting for each, as a local slide's open reads its file's structure. It returns
/// once the structure has arrived; @p network_fn may complete each request before it returns or on
/// another thread, never on one that waits for this call, which waits until each opening request completes or is dropped. The slide then reads as a local one does
/// (get_slide_info, read_tile, get_tile, get_cipher), its tiles from the cache; it keeps no network
/// function. A header recording a FILE_SIZE shorter than a header and summary is
/// SlideError::REMOTE_NOT_IRIS_FILE naming it; a request size whose least passes its most or whose most is 0,
/// or a cache larger than this build addresses, is REMOTE_FETCH_FAILED naming the values; a read that fails returns the network function's
/// own Result; bytes refused return the refusal the completion returns. A failure leaves @p slide
/// unchanged. Safe on any thread.
template <NetworkFn Network>
[[nodiscard]] Iris::Result open_remote_slide (const RemoteSlideOpenInfo& info, Network&& network_fn, Slide& slide) noexcept;

// RTM Phantom_04
/// Hands @p network_fn the next request for the tiles reads of @p slide found missing, inline, before
/// returning, planned around the oldest wanted tile still unclaimed (D13), a tile the caller no longer wants
/// (want_tiles) let go on the way: one run of wanted tiles, so a
/// caller who calls until @p requested is false has every run in flight at once. A failed request's tiles come first,
/// so a network function that fails at once is handed that retry again on the next call: a loop stops after a request
/// fails, and tries again later. @p requested says whether @p network_fn was called: false when nothing is wanted, and for
/// a slide opened from a local file. A cache too full for the request is IFE's FileError::ARENA_EXHAUSTED
/// (its Builder refused the claim) naming the request's size and the bytes kept for tiles, and its tiles
/// stay wanted. No slide is SlideError::REMOTE_FETCH_FAILED. Safe on any thread.
template <NetworkFn Network>
[[nodiscard]] Iris::Result fetch_tiles (const Slide& slide, Network&& network_fn, bool& requested) noexcept;

// RTM Phantom_09
/// Calls @p on_tiles_received on the calling thread, once, with every tile of @p slide that arrived since
/// the last drain, in the order they arrived; not at all when none has. A reply read whole makes its tiles
/// readable together, and a reply received in pieces makes them readable as they come
/// (FetchCompletion::on_received), so a caller that drains as it goes, once a frame say, is told of each
/// tile once, soon after it arrives, on a thread of its own and never the network function's (decided
/// 2026-12-08: nothing may slow the thread draining the socket). The tiles are kept only for a slide
/// opened with RemoteSlideOpenInfo::keep_retrieved_tile_indices; for another, and for a slide opened from
/// a local file, nothing is drained. No slide is SlideError::REMOTE_FETCH_FAILED. Safe on any thread.
template <OnTilesReceived OnReceived>
[[nodiscard]] Iris::Result drain_on_received_callbacks (const Slide& slide, OnReceived&& on_tiles_received) noexcept;

// RTM Phantom_10
/// A caller's callback for the tiles let go: given them as one span, it throws nothing.
template <class F>
concept OnTilesReleased = std::is_nothrow_invocable_v<F&, std::span<const RemoteTile>>;

// RTM Phantom_10
/// Says which tiles of @p slide the caller still wants, the tiles in its view, so a pan fetches what is on screen
/// and lets go of what left it (decided 2026-12-10 by the maintainer). Each tile of @p wanted that is neither
/// readable nor in flight is wanted from this call on, and queued if it was not, as a read of it would queue it.
/// The queue stays oldest first, with a short circuit: a queued tile that is neither in the latest @p wanted
/// nor read since is let go when fetch_tiles reaches it: it returns to not wanted and no request carries it, so
/// a later read or want_tiles queues it again. @p on_released is called on the calling thread, once, with every tile let go
/// since the last call, in the order they were let go; not at all when none was: a caller keeping a set of the
/// tiles it awaits erases them, so it reads them again when they come back into view. A caller that never calls
/// want_tiles fetches every tile its reads queue, as before. A tile in flight or readable is left as it is.
/// Call it from one thread at a time, typically once a frame before the fetch; a read made on another thread
/// while it runs may be let go. A tile @p wanted names that the slide does not have is
/// SlideError::REMOTE_FETCH_FAILED naming its layer and tile, and nothing is changed; no slide is
/// REMOTE_FETCH_FAILED. For a slide opened from a local file nothing is wanted or let go. A tile reported let go
/// may still arrive, when a read or a later want_tiles wants it again, or a fetch carries it beside a wanted
/// neighbour, before it is set free; its arrival is then reported by drain_on_received_callbacks as any other.
/// A call that fails after taking reports from the slide loses them: the tiles are let go all the same, and a
/// later read queues any of them again. A fetch that cannot keep a report for want of memory fails, and the
/// tile is set free unreported, so a later read queues it again.
template <OnTilesReleased OnReleased>
[[nodiscard]] Iris::Result want_tiles (const Slide& slide, std::span<const RemoteTile> wanted, OnReleased&& on_released) noexcept;

// ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~ //
// MARK: - Implementation
// ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~ //

namespace detail {
/// The cache behind a remote slide, as the templates above pass it to the library's built halves.
using Remote = std::shared_ptr<Phantom_t>;
/// open_remote_slide's first half: the cache for @p info, nothing read.
[[nodiscard]] IRIS_EXPORT Iris::Result create_remote (const RemoteSlideOpenInfo& info, Remote& remote) noexcept;
/// The cache's next request into @p request, its completion empty when there is none.
[[nodiscard]] IRIS_EXPORT Iris::Result next_fetch (const Remote& remote, FetchRequest& request) noexcept;
/// Waits while an opening request is in flight, then returns what it came to: the network function's
/// failure, the refusal of its bytes, or success with @p slide set once the structure has arrived.
[[nodiscard]] IRIS_EXPORT Iris::Result await_opening (const Remote& remote, Slide& slide) noexcept;
/// The cache behind @p slide into @p remote; empty for a slide opened from a local file.
[[nodiscard]] IRIS_EXPORT Iris::Result remote_of (const Slide& slide, Remote& remote) noexcept;
/// Every tile that arrived since the last drain, appended to @p tiles.
[[nodiscard]] IRIS_EXPORT Iris::Result take_tiles_received (const Remote& remote, std::vector<RemoteTile>& tiles) noexcept;
// RTM Phantom_10
/// Wants @p wanted as of a new view; every tile let go since the last call appended to @p released.
[[nodiscard]] IRIS_EXPORT Iris::Result want (const Remote& remote, std::span<const RemoteTile> wanted,
                                             std::vector<RemoteTile>& released) noexcept;
} // namespace detail

template <NetworkFn Network>
Iris::Result open_remote_slide(const RemoteSlideOpenInfo& info, Network&& network_fn, Slide& slide) noexcept
{
    detail::Remote remote;
    Iris::Result step = detail::create_remote(info, remote);
    Slide opened;
    while (step.succeeded() && !opened) {
        {
            FetchRequest request;
            step = detail::next_fetch(remote, request);
            if (step.succeeded() && request.complete) network_fn(std::move(request));
        }   // a request the network function left untaken completes as dropped here, before the wait
        if (step.succeeded()) step = detail::await_opening(remote, opened);
    }
    if (step.succeeded()) slide = std::move(opened);
    return step;
}

template <NetworkFn Network>
Iris::Result fetch_tiles(const Slide& slide, Network&& network_fn, bool& requested) noexcept
{
    requested = false;
    detail::Remote remote;
    Iris::Result taken = detail::remote_of(slide, remote);
    if (taken.failed() || !remote) return taken;
    FetchRequest request;
    taken = detail::next_fetch(remote, request);
    requested = taken.succeeded() && static_cast<bool>(request.complete);
    if (requested) network_fn(std::move(request));
    return taken;
}

template <OnTilesReceived OnReceived>
Iris::Result drain_on_received_callbacks(const Slide& slide, OnReceived&& on_tiles_received) noexcept
{
    detail::Remote remote;
    Iris::Result taken = detail::remote_of(slide, remote);
    if (taken.failed() || !remote) return taken;
    std::vector<RemoteTile> tiles;
    taken = detail::take_tiles_received(remote, tiles);
    if (taken.succeeded() && !tiles.empty()) on_tiles_received(std::span<const RemoteTile>(tiles));
    return taken;
}

template <OnTilesReleased OnReleased>
Iris::Result want_tiles(const Slide& slide, std::span<const RemoteTile> wanted, OnReleased&& on_released) noexcept
{
    detail::Remote remote;
    Iris::Result taken = detail::remote_of(slide, remote);
    if (taken.failed() || !remote) return taken;
    std::vector<RemoteTile> released;
    taken = detail::want(remote, wanted, released);
    if (taken.succeeded() && !released.empty()) on_released(std::span<const RemoteTile>(released));
    return taken;
}
} // namespace IrisSlide
#endif /* IrisSlideRemote_hpp */
