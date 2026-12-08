/**
 * @file IrisSlidePhantom.hpp
 * @brief A slide in an object store or on a network share, read through its phantom (ARCHITECTURE
 * D13): a local stand-in for the whole file that asks the caller's transport for the byte ranges it
 * needs and does no I/O of its own.
 *
 * RTM Phantom_01, Phantom_03, Phantom_04, Phantom_05, Phantom_06
 *
 * The transport contract follows an asynchronous I/O library's completion handlers (Boost.Asio's,
 * for one): `fetch_missing` hands the caller's `fetch` a FetchRequest naming a range of the remote
 * file and the region of the phantom's arena the bytes go to, with a FetchCompletion that the
 * transport calls once, from any thread, when the bytes are there or the request failed. The
 * phantom asks for every range itself, in order: the file header and IFE's file summary after it
 * first, then the span of blocks the summary names (for a slide written without the summary, the span from
 * the tile table and then the blocks it names below it), then requests for the tiles that reads found missing.
 * Every request is the same type, so one transport and one loop serve them all:
 *
 * @code
 *   IrisSlide::Phantom phantom;
 *   IrisSlide::create_phantom({.source = url, .file_size = size}, phantom);   // nothing read yet
 *   bool requested = true;
 *   while (requested)   // a fetch thread; it waits on its own signal when nothing is requested
 *       IrisSlide::fetch_missing(phantom, [](IrisSlide::FetchRequest&& request) noexcept {
 *           http_get_range(request.source, request.range, request.destination, std::move(request.complete));
 *       }, requested);
 *   IrisSlide::Slide slide;
 *   IrisSlide::get_phantom_slide(phantom, slide);   // the Slide, once the structure has landed
 * @endcode
 *
 * A read of a tile the phantom does not hold yet is a success that says so (TileReadInfo::resident
 * and TileGetInfo::resident false) and queues the tile once; the caller's fetch loop then requests
 * the request that holds it. The Python binding drives a phantom itself behind open_remote_slide, whose
 * reads wait for their tiles; this header is for a caller with a transport of its own. The full
 * reference, with the states a tile passes through, is docs/remote_slides.md.
 */
#ifndef IrisSlidePhantom_hpp
#define IrisSlidePhantom_hpp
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

#include "IrisFileTypes.hpp"
#include "IrisSlideTypes.hpp"
#include "IrisTypes.hpp"

namespace IrisSlide {
class Phantom_t;
/// A remote slide's phantom: its arena, its tile table and the requests in flight. Made only by
/// create_phantom; its Slide comes from get_phantom_slide once the slide's structure has landed.
using Phantom = std::shared_ptr<Phantom_t>;

// RTM Phantom_04
/// The bytes one request for tiles may span: at least `least`, so a request is not spent on one
/// small tile when free tiles lie beside it, and at most `most`, the bytes one connection carries in a request. Both in
/// bytes; `least` at most `most`.
struct RequestBytes {
    Iris::File::Size least = 0;
    Iris::File::Size most  = 0;
};
/// A request size taken from the link (PhantomDesc::request_size left empty): its least is the bytes the link
/// moves in about one round trip, twice the most bytes per second a request has moved times the
/// shortest time a request has taken, from hand-out to completion, kept between LINK_REQUEST_FLOOR and
/// LINK_REQUEST_CEILING; its most is LINK_REQUEST_SPREAD times its least. Each landed request updates
/// both measures, so on a link whose round trip outlasts its transfers each request spans about twice
/// the one before, until a request spends about as long in transfer as in waiting for its first byte
/// (decided 2026-12-07: the hosted test slide, 248 ms a request, took 29 requests and 8.1 s for a
/// 16 x 16-tile view at a fixed 64 to 256 KiB, and 2 requests and 1.9 s at 4 to 16 MiB).
constexpr Iris::File::Size LINK_REQUEST_FLOOR   = Iris::File::Size {64} << 10;
/// The most a request size taken from the link takes as its least: the bytes a link of 1 Gbit/s moves in
/// about 134 ms, so one request claims at most four times this of the arena on the fastest link.
constexpr Iris::File::Size LINK_REQUEST_CEILING = Iris::File::Size {16} << 20;
/// A request sized from the link takes wanted tiles up to this many times its least, so a view whose
/// tiles were all read before the fetch fills fewer, larger requests.
constexpr Iris::File::Size LINK_REQUEST_SPREAD  = 4;

// RTM Phantom_04
/// How many requests for tiles the caller's transport carries at once, which decides how each is planned
/// (decided 2026-12-08, D13). Measured over links of 4 to 64 MiB/s and round trips of 10 to 160 ms, a
/// transport carrying many fetched a view and two pans fastest when each request was one run of wanted
/// tiles, their round trips overlapping; one carrying a request at a time did best with requests that take
/// every wanted tile within the request's most and pad to its least, since its next reads use the tiles
/// between.
enum class RequestsInFlight : std::uint8_t {
    ONE,    ///< one request at a time: each takes every wanted tile within its most and pads to its least
    MANY,   ///< several at once: each is one run of wanted tiles, padded to its least only for a lone read
};

/// A range of the remote file's bytes: `size` bytes from byte `offset`.
struct ByteRange {
    Iris::File::Offset offset = 0;
    Iris::File::Size   size   = 0;
    bool operator== (const ByteRange&) const = default;
};

// RTM Phantom_01
/// What create_phantom needs: the remote file's length, from the store's listing or a HEAD request,
/// and how the phantom may spend requests and memory.
struct PhantomDesc {
    Context          context   = nullptr;          ///< the codec context its Slide decodes with; null makes one
    /// The remote file as the transport names it (a URL, an object key), handed back in every
    /// FetchRequest, so one transport serves every phantom, and named in every refusal.
    std::string      source;
    Iris::File::Size file_size = 0;                ///< the remote file's length in bytes
    /// The bytes one request for tiles may span, fixed; left empty, each request is sized from the
    /// link the requests have measured (LINK_REQUEST_FLOOR).
    std::optional<RequestBytes> request_size;
    /// The bytes kept for landed tiles; 0 keeps as many as the file holds. Every landed tile stays
    /// until the phantom's last owner lets it go (D13). A request, given a size or sized from the link, is
    /// held to the room left, so a full arena refuses only a wanted tile that does not fit.
    Iris::File::Size capacity  = 0;
    /// How many requests the transport carries at once; ONE, the default, plans as a phantom always has.
    RequestsInFlight in_flight = RequestsInFlight::ONE;
};

namespace detail {
/// What a request was for: the phantom's own record, carried by its completion. A preamble, so the
/// completion holds it by value; the caller reads none of it.
struct Request {
    enum class Kind : std::uint8_t { HEADER, STRUCTURE, TILES };
    Kind               kind     = Kind::TILES;
    ByteRange          range    {};   ///< the file bytes asked for
    Iris::File::Offset at       = 0;  ///< where in the arena they land
    std::uint64_t      identity = 0;  ///< a request's: its tiles' state words carry it while it is in flight
    std::uint32_t      first    = 0;  ///< a request's tiles, by their place in file order: [first, end)
    std::uint32_t      end      = 0;
    /// When the phantom handed the request out: a request sized from the link is measured from here.
    std::chrono::steady_clock::time_point sent {};
};
} // namespace detail

// RTM Phantom_05
/// The completion handler of one FetchRequest, move-only. The transport calls it once, from any
/// thread, after writing the request's range into its destination, with success, or with its own
/// failure when the range could not be read. It lands the bytes: the header's completion finds the
/// span of blocks to ask for next, the structure's opens the slide, and the completion of a request for tiles checks each
/// tile's frame and makes the tiles resident. A failed request is asked for again by a later
/// fetch_missing. A completion destroyed without being called completes as failed, so its range is
/// asked for again; a second call is refused. It holds the phantom, which lives while it does.
class FetchCompletion {
public:
    FetchCompletion() noexcept = default;
    FetchCompletion(FetchCompletion&& other) noexcept = default;
    IRIS_EXPORT FetchCompletion& operator= (FetchCompletion&& other) noexcept;
    FetchCompletion(const FetchCompletion&) = delete;
    FetchCompletion& operator= (const FetchCompletion&) = delete;
    IRIS_EXPORT ~FetchCompletion();

    /// Lands the request: @p fetched is the transport's Result. Returns what landing found: success;
    /// @p fetched itself when it failed; when the bytes are refused, IFE's domain and code for a fault
    /// IFE's rules define (a block failing IFE's check, a tile entry or frame IFE's lift would refuse, the
    /// structure the lift refuses), as a local slide's open returns them (D12), and
    /// SlideError::REMOTE_VALIDATION_FAILED for the phantom's own checks (FILE_SIZE against the store's
    /// length, the summary within the first request), each naming the block, field or tile and its
    /// value; the phantom then refuses every later call with it, or for a request for tiles asks for its tiles
    /// again. REMOTE_FETCH_FAILED for a second call.
    [[nodiscard]] IRIS_EXPORT Iris::Result operator() (const Iris::Result& fetched) noexcept;
    /// Whether this completion still has a request to land.
    explicit operator bool () const noexcept { return _phantom != nullptr; }

private:
    friend class Phantom_t;
    FetchCompletion(Phantom phantom, const detail::Request& request) noexcept
        : _phantom(std::move(phantom)), _request(request) {}
    Phantom         _phantom;   ///< the phantom the request is for; empty once completed
    detail::Request _request;   ///< which request, as the phantom issued it
};

/// One range the phantom asks the caller's transport for.
struct FetchRequest {
    std::string_view     source;        ///< PhantomDesc::source, valid while the request is
    ByteRange            range;         ///< the remote file's bytes to read
    std::span<std::byte> destination;   ///< exactly range.size bytes in the phantom's arena, to write them into
    std::uint32_t        tiles = 0;     ///< the encoded tiles a request carries, for a transport's own accounting; 0 for the opening's requests
    FetchCompletion      complete;      ///< called once when they are written, or the read failed
};

/// A transport: a callable taking a FetchRequest by value, that starts the read and returns. It may
/// complete the request before it returns or later on another thread, and throws nothing.
template <class F>
concept FetchTransport = std::is_nothrow_invocable_v<F&, FetchRequest&&>;

// RTM Phantom_01
/// Makes @p phantom for a remote file of @p desc's size, into @p phantom: its arena reserved,
/// nothing read; its first request, for the file header and IFE's file summary, waits for
/// fetch_missing. A file shorter than a file header is SlideError::REMOTE_NOT_IRIS_FILE naming its
/// size; a request size given whose least passes its most or whose most is 0, or an arena larger than
/// this build addresses, is REMOTE_FETCH_FAILED naming the values. A failure leaves @p phantom unchanged.
[[nodiscard]] IRIS_EXPORT Iris::Result create_phantom (const PhantomDesc& desc, Phantom& phantom) noexcept;

// RTM Phantom_04
/// Takes the phantom's next request and calls @p fetch with it, inline, before returning. The
/// requests come in order: the header and summary; once they land, the span of blocks the summary
/// names; once that lands, a request for the tiles reads found missing, planned around the oldest wanted
/// tile still unclaimed (D13). @p requested says whether @p fetch was called: false when nothing is
/// wanted, or while the header's or the structure's request is in flight. A phantom whose header or
/// structure was refused returns that refusal; an arena too full for the request is IFE's
/// FileError::ARENA_EXHAUSTED (its Builder refused the claim) naming the request's size and the bytes
/// kept for tiles, and its tiles stay wanted. Safe on any thread.
template <FetchTransport Fetch>
[[nodiscard]] Iris::Result fetch_missing (const Phantom& phantom, Fetch&& fetch, bool& requested) noexcept;

// RTM Phantom_06
/// The phantom's Slide, into @p slide, once the slide's structure has landed; an empty @p slide
/// before then, and a success. The Slide reads as a local one does (get_slide_info, read_tile,
/// get_tile, get_cipher), its tiles from the phantom: a tile not yet landed reads as not resident
/// and is queued for fetch_missing. It holds the phantom. A phantom whose header or structure was
/// refused returns that refusal. Safe on any thread.
[[nodiscard]] IRIS_EXPORT Iris::Result get_phantom_slide (const Phantom& phantom, Slide& slide) noexcept;

// RTM Phantom_06
/// The phantom behind @p slide, into @p phantom, so a caller holding only the Slide (a binding that
/// opened it from a URL, say) can fetch what its reads found missing; an empty @p phantom for a slide
/// opened from a local file, and a success. It shares the slide's ownership. No slide is
/// SlideError::REMOTE_FETCH_FAILED. Safe on any thread.
[[nodiscard]] IRIS_EXPORT Iris::Result get_slide_phantom (const Slide& slide, Phantom& phantom) noexcept;

// ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~ //
// MARK: - Implementation
// ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~ //

namespace detail {
/// fetch_missing's half that the library builds: the phantom's next request into @p request, its
/// completion empty when there is none.
[[nodiscard]] IRIS_EXPORT Iris::Result next_fetch (const Phantom& phantom, FetchRequest& request) noexcept;
} // namespace detail

template <FetchTransport Fetch>
Iris::Result fetch_missing(const Phantom& phantom, Fetch&& fetch, bool& requested) noexcept
{
    FetchRequest request;
    const Iris::Result taken = detail::next_fetch(phantom, request);
    requested = taken.succeeded() && static_cast<bool>(request.complete);
    if (requested) fetch(std::move(request));
    return taken;
}
} // namespace IrisSlide
#endif /* IrisSlidePhantom_hpp */
