# Remote Slides

Iris Slide reads a slide kept in a remote object store (Cloudflare R2, Amazon S3, Google Cloud Storage) via a
streaming protocol. A scheduler works out the byte ranges needed and keeps them in a local slide cache, from which
tiles are read as if the slide were on disk.

> [!NOTE]
> Iris-Slide carries no network I/O: the remote slide names the byte ranges it needs and cuts the bytes into tiles as
> they arrive, and the calling application, which owns its connections, supplies a *network function* that fetches each
> range. The Python binding supplies one, built on the standard library.

The public calls are in [`include/IrisSlideRemote.hpp`](../include/IrisSlideRemote.hpp); the decision and its reasons
are D13 in [ARCHITECTURE](../development/ARCHITECTURE.md).

- [Using Remote Slides](#using-remote-slides)
  - [Pseudo Code](#pseudo-code)
  - [C++ Remote API](#c-remote-api)
  - [Python Remote API](#python-remote-api)
  - [JavaScript Remote API](#javascript-remote-api)
- [How a remote read works](#how-a-remote-read-works)
- [Pre-Built ASIO Drop-in](#pre-built-asio-drop-in)
- [Details](#details)

## Using Remote Slides

### Pseudo Code

Three pieces are yours: a **network function** that moves bytes, an **on_tiles_received callback** that draws the
tiles that arrived, and the **viewer's frame loop** that ties them together.

```ruby
# 1. The network function: moves one byte range from the store into the slide's cache.
#    It runs on your network thread and never draws; it only says how many bytes are in.
def network_fn(request):
    reply = http_get(request.source, range=(request.offset, request.offset + request.size - 1))
    written = 0
    for chunk in reply.read_some():                   # each chunk as the socket delivers it
        request.destination[written:written + len(chunk)] = chunk
        written += len(chunk)
        request.on_received(written)                  # every tile now whole becomes readable
    if reply.failed:
        request.complete(reply.error)                 # what arrived stays; the rest is asked for again
    else:
        request.complete()

# 2. The callback: the tiles that arrived since the last drain, as (layer, tile) pairs.
#    It runs on the viewer's thread, so it can decode and draw.
def on_tiles_received(tiles):
    for layer, tile in tiles:
        if in_view(layer, tile):
            draw(layer, tile, read_tile(slide, layer, tile))   # in the cache now: no wait

# 3. The viewer: open once, then each frame read what is in view, send what is missing,
#    and draw what came.
slide = open_remote_slide(source, network_fn, keep_retrieved_tile_indices=True)   # two range requests

while viewer_is_open():                               # every frame
    for layer, tile in view():
        pixels, info = read_tile(slide, layer, tile)
        if info.resident:
            draw(layer, tile, pixels)                 # already cached; otherwise queued, nothing waits
    want_tiles(slide, view(), forget)                 # queued tiles that left the view are let go before a fetch;
                                                      # forget(tiles) gets them, to read again if they come back
    while fetch_tiles(slide, network_fn):             # one request per run of queued tiles, all in flight
        pass
    notify_new_tiles(slide, on_tiles_received)      # pumps the viewer with whatever has arrived
```

A slow reply arrives over several frames, and each frame's drain draws the tiles that finished since the last one, so
the view fills in tile by tile without waiting for a whole request. The slide never stores the network function;
you pass it to each call that needs it.

### C++ Remote API

```cpp
#include <Iris/IrisSlideRemote.hpp>

const auto network_fn = [](IrisSlide::FetchRequest&& request) noexcept {
    http_get_range(request.source, request.range, request.destination,
                   std::move(request.complete));   // calls complete.on_received as bytes arrive, then complete
};
IrisSlide::Slide slide;
IrisSlide::open_remote_slide({.source = url, .keep_retrieved_tile_indices = true}, network_fn, slide);

// read_tile, get_tile and get_slide_info work as for a local slide; a tile not here yet reads as not resident.
bool requested = true;
while (requested) IrisSlide::fetch_tiles(slide, network_fn, requested);
IrisSlide::drain_on_received_callbacks(slide, [](std::span<const IrisSlide::RemoteTile> tiles) noexcept {
    for (const auto& [layer, tile] : tiles) redraw(layer, tile);
});
```

After a pan, before the fetch, say which tiles are still in view; the queued tiles that left it are let go before
any request carries them, and are handed back so you stop waiting for them:

```cpp
const std::vector<IrisSlide::RemoteTile> in_view = visible_tiles();
IrisSlide::want_tiles(slide, in_view, [](std::span<const IrisSlide::RemoteTile> tiles) noexcept {
    for (const auto& [layer, tile] : tiles) awaited.erase({layer, tile});
});
```

| Call | Does |
|---|---|
| `open_remote_slide(info, network_fn, slide)` | reads the structure through `network_fn` and returns once it has arrived, as `open_slide` reads a local file |
| `fetch_tiles(slide, network_fn, requested)` | hands `network_fn` the next request for queued tiles; `requested` is false when none is left |
| `drain_on_received_callbacks(slide, on_tiles_received)` | calls `on_tiles_received` on your thread with the tiles that arrived since the last drain |
| `want_tiles(slide, wanted, on_released)` | wants `wanted` (the tiles in view) and lets go of every queued tile outside it when a fetch reaches it; calls `on_released` on your thread with the tiles let go since the last call |

`RemoteSlideDesc`: `source` (the name your network function reads, handed back in every request), `context`,
`request_size` (empty: [sized from the link](#planning-and-sizing)), `capacity` (bytes kept for tiles; 0: as many as
the file holds) and `keep_retrieved_tile_indices` (needed for `drain_on_received_callbacks`). The file's size comes
from its own header.

A `FetchRequest` carries `source`, `range` (`offset`, `size`), `destination` (exactly `range.size` bytes of the
cache), `tiles` (how many it carries) and `complete`. The network function:

- writes the range into `destination`, then calls `complete(Iris::Result::success())`, or `complete` with its own
  failure;
- may call `complete.on_received(n)` as bytes arrive, `n` never falling, so each tile is readable as soon as its bytes
  are in;
- may complete on any thread, but not on a thread waiting in `open_remote_slide`, which waits until each opening
  request completes or is dropped;
- never needs to retry: a failed or dropped request's missing tiles are asked for again by the next `fetch_tiles`,
  before any other tile. A network function that fails at once is handed that retry again on the next call, so a loop
  calling `fetch_tiles` until nothing is requested stops after a request fails, and tries again on a later frame.

### Python Remote API

```python
from Iris import Slide

slide = Slide.open_remote_slide("https://examples.iris.aptix.bio/decode-goldens/iris/grid_8x8.jpeg.iris")
pixels, info = slide.read_tile(3, 0)                                    # waits for the tile
slide.read_tile(3, 1, callback=lambda future: show(*future.result()))   # returns at once
```

Given an HTTP or HTTPS URL and no network function, the binding fetches with its own (`Iris/remote.py`, the standard
library's `http.client`, one kept connection per thread and host) and reads wait for their tiles. With your own:

```python
def network_fn(request):   # .source, .offset, .size, .destination (a writable memoryview), .tiles
    read_range_into(request.source, request.offset, request.size, request.destination,
                    on_received=request.on_received)   # optional
    request.complete()                                  # or request.complete("why it failed")

slide = Slide.open_remote_slide("bucket/slide.iris", network_fn=network_fn, keep_retrieved_tile_indices=True)
pixels, info = slide.read_tile(3, 0)          # info.resident is False until the tile arrives
while Slide.fetch_tiles(slide, network_fn):
    pass
Slide.drain_on_received_callbacks(slide, redraw)   # redraw gets a list of (layer, tile)
Slide.want_tiles(slide, in_view, forget)            # after a pan: forget gets the (layer, tile) let go
```

`open_remote_slide` also takes `request_least` and `request_most` (a fixed request size, both or neither), `capacity`
and `codec_context`. An exception your network function raises comes out of `fetch_tiles`, and the request is asked
for again.

### JavaScript Remote API

Not yet in this form. Today the npm module opens a hosted slide with `openIrisSlide(url)` (after
`validateFileStructure(url)`) and `getSlideTile(layer, tile)` fetches each tile with its own range request; see the
[JavaScript examples](reading.md#javascript). The remote API above, with the browser's `fetch()` as the network function, is
planned for it.

## How a remote read works

Once the slide is open, each read goes through five steps:

1. **A read queues the tile it wants.** A read of a tile the cache does not hold yet returns at once, saying the tile
   is not readable yet (`TileReadInfo::resident` false), and the tile is queued, once however many reads ask for it.
2. **The queue is drained using the file's cached structure.** The file's structure is cached locally, so the byte
   ranges and the best range to fetch are calculated within the calling application, rapidly. The queue is oldest first (FIFO). A caller that says which tiles are still in view (`want_tiles`) releases every queued tile outside the viewer window, so a pan does not fetch tiles that left the screen.
3. **A scheduler builds a request.** A request is one byte range of the remote file: a run of queued tiles around the
   oldest one, sized from the link's measured bandwidth and round trip. It will attempt to capture as many requested tiles in a single request range as it can.
4. **The bytes arrive straight into the local cache and are cut into tiles as they come.** The network function reads
   the reply into the request's region of the cache and reports how many bytes it has written with
   `FetchCompletion::on_received`; each tile whose bytes are all in is checked and made readable at once, before the
   rest of the reply arrives. The reply is written where the tiles are read from, so no tile is copied after it
   arrives.
5. **The caller is told which tiles arrived.** `drain_on_received_callbacks` hands the tiles that arrived since the
   last drain to the caller's callback, on the caller's thread, so the application can draw them.

```mermaid
sequenceDiagram
    autonumber
    participant R as Reader (a viewer's thread)
    participant C as Local cache (inside the Slide)
    participant N as Caller's network function
    participant S as Object store
    R->>C: read_tile(layer, tile)
    C-->>R: not readable yet -- the tile is queued
    R->>C: want_tiles(slide, the tiles in view, on_released)
    C-->>R: on_released(the queued tiles let go since the last call)
    N->>C: fetch_tiles(slide, network_fn)
    C->>N: one byte range, its destination in the cache, a completion
    N->>S: GET, Range: bytes=offset-end
    S-->>C: reply bytes, written straight into the cache
    N->>C: on_received(bytes so far), repeated as the reply arrives
    C->>C: each whole tile checked and made readable
    N->>C: complete(result)
    R->>C: drain_on_received_callbacks (the caller's own thread)
    C-->>R: the tiles that arrived since the last drain
```

> [!CAUTION]
> Run your `on_tiles_received` callback, the one `drain_on_received_callbacks` calls, on a thread of your own, such as a worker or a web worker, and keep it off the network thread: the network thread calls `FetchCompletion::on_received` and `complete` as bytes arrive, and caller code run there would slow its draining of the network buffer.

## Pre-Built ASIO Drop-in

Iris-Slide carries no networking of its own, since the transport belongs to your application, but a working one is
short. This drop-in reads a slide over plain HTTP with standalone [Asio](https://think-async.com/Asio/) (vcpkg
`asio`): one network thread runs an `asio::io_context`, the network function posts each request to it and returns,
and the reply's body is read straight into the request's bytes of the slide's cache, telling the slide after each
read so each tile is readable as soon as it is whole.

```cpp
#include <asio.hpp>
#include <cctype>
#include <Iris/IFE_Primitives.hpp>   // Iris::File::Offset and Size, which IrisSlideRemote.hpp names
#include <Iris/IrisSlideRemote.hpp>
#include <string>
#include <thread>

// One network thread. Its io_context runs until the network is destroyed.
struct Network {
    asio::io_context io;
    asio::executor_work_guard<asio::io_context::executor_type> work = asio::make_work_guard(io);
    std::thread      thread {[this] { io.run(); }};
    ~Network() { work.reset(); io.stop(); thread.join(); }
};

// Reads one request's range of an http://host[:port]/path URL into its destination, on the network thread.
void read_range(asio::io_context& io, const std::string& url, IrisSlide::FetchRequest request)
{
    const auto fail = [&request, &url](const std::string& why) {
        (void)request.complete(Iris::Result::failure(Iris::Domain::IRIS_SLIDE, IrisSlide::SlideError::REMOTE_FETCH_FAILED,
                                                     url + " bytes " + std::to_string(request.range.offset) + ": " + why));
    };
    try {
        const std::size_t scheme = url.find("://");
        if (scheme == std::string::npos) return fail("not an http://host/path URL");
        const std::size_t host_at = scheme + 3, path_at = url.find('/', host_at);
        if (path_at == std::string::npos) return fail("not an http://host/path URL");
        std::string host = url.substr(host_at, path_at - host_at), port = "80";
        if (const auto colon = host.find(':'); colon != std::string::npos) { port = host.substr(colon + 1); host.resize(colon); }
        asio::ip::tcp::socket socket(io);
        asio::connect(socket, asio::ip::tcp::resolver(io).resolve(host, port));
        const auto last = request.range.offset + request.range.size - 1;
        const std::string get = "GET " + url.substr(path_at) + " HTTP/1.1\r\nHost: " + host + "\r\nRange: bytes=" +
                                std::to_string(request.range.offset) + "-" + std::to_string(last) + "\r\nConnection: close\r\n\r\n";
        asio::write(socket, asio::buffer(get));
        constexpr std::size_t HEAD_LIMIT = 16 * 1024;   // a reply head longer than this fails the read
        asio::streambuf head(HEAD_LIMIT);
        const std::size_t head_bytes = asio::read_until(socket, head, "\r\n\r\n");
        std::string status(asio::buffers_begin(head.data()), asio::buffers_begin(head.data()) + head_bytes);
        for (char& c : status) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));   // header names ignore case
        if (status.find(" 206 ") == std::string::npos) return fail("the reply was not 206 Partial Content");
        // The reply must carry exactly the range asked for, or its bytes would land on the wrong tiles.
        const std::string range = "bytes " + std::to_string(request.range.offset) + "-" + std::to_string(last) + "/";
        if (status.find("\r\ncontent-range: " + range) == std::string::npos) return fail("the reply's Content-Range is not " + range);
        // Body bytes read with the head come first, then the rest straight into the cache.
        const std::span<std::byte> into = request.destination;
        std::size_t written = asio::buffer_copy(asio::buffer(into.data(), into.size()), head.data() + head_bytes);
        while (written < into.size()) {
            if (request.complete.on_received(written).failed()) return;   // the slide refused the bytes; it asks again
            written += socket.read_some(asio::buffer(into.data() + written, into.size() - written));
        }
        if (request.complete.on_received(written).failed()) return;
        (void)request.complete(Iris::Result::success());
    } catch (const std::exception& error) {
        fail(error.what());   // the slide keeps what arrived and asks for the rest again
    }
}

int main()
{
    Network network;
    // The network function: hands the request to the network thread and returns at once.
    const auto network_fn = [&network](IrisSlide::FetchRequest&& request) noexcept {
        std::string url(request.source);   // the source is valid only while the request is pending: keep a copy
        asio::post(network.io, [&network, url = std::move(url), request = std::move(request)]() mutable {
            read_range(network.io, url, std::move(request));
        });
    };
    // Then, as in the C++ Remote API above: fetch_tiles(slide, network_fn, requested) each frame.
    IrisSlide::Slide slide;
    const Iris::Result opened = IrisSlide::open_remote_slide(
        {.source = "http://slides.example/case.iris", .keep_retrieved_tile_indices = true}, network_fn, slide);
    return opened.failed() ? 1 : 0;
}
```

It opens one connection a request and reads with Asio's blocking calls on the network thread, which is enough to see
tiles arrive. A viewer built on this library can take the design further with asynchronous reads.

## Details

**Opening.** Two requests: the file header and IFE's file summary from byte 0, then the span from the first block the
summary names to the file's end. A slide written without the summary takes a third, for the blocks its tile table
names below it.

**Planning and sizing.** A request is one run of queued tiles, cut at the first tile no read wants, and every run goes
out at once, so their round trips overlap. A lone read with nothing queued beside it is padded with its neighbours up to
the request's least, so a round trip is not spent on one small tile. With no `request_size`, the least is twice the
fastest rate a request has moved times the shortest time one has taken (the link's bandwidth-delay product), between
`LINK_REQUEST_FLOOR` (64 KiB) and `LINK_REQUEST_CEILING` (16 MiB), and the most four times that
(`LINK_REQUEST_SPREAD`). Over the hosted store this took a 16 × 16-tile view from 29 requests and 8.1 s at a fixed
64 KiB to 2 requests and 1.9 s.

**Tiles that left the view.** `want_tiles` marks each tile it names with the view it is wanted in, one counter that
rises with every call, kept in the tile's state word; a read marks its tile with the latest view. A fetch that pops a
tile wanted only in an earlier view sets it back to not wanted by compare-and-swap, requests nothing for it and keeps it
for the next `want_tiles` to report; a later read or `want_tiles` naming it queues it again. The planner counts such a
tile as unwanted, so a run stops at it. A caller that never calls `want_tiles` fetches every tile its reads queue.

**Failures and retries.** A request fails when its read errs, its reply is cut short, its completion is dropped, or a
tile frame it carries is refused. The tiles that arrived stay readable; the rest are asked for again, before any new
tile, into the cache bytes the request already reserved, so a failing link uses no more memory. A refused frame retries
that tile alone.

**The cache.** One memory reservation that costs only the pages written: the file's structure at its own offsets, so
IFE's Parser reads it in place, then one 64-bit state word per tile, then each request's tiles. Tiles stay until the
slide's last owner lets it go; `capacity` bounds them. A tile's state changes by one atomic compare-and-swap or release
store, so no reader or fetch waits on another.

**Z-stacked tiles.** Each is one AV1 stream with IFE's tile frame before it, fetched and checked whole.

**Refusals.** Every refusal names the source up to its first `?` or `#`, so a signed URL's token or an identifier
in its query or fragment is never shown. A header, summary, tile table or tile entry IFE's checks refuse returns
IFE's own domain and code, as a local open does. A header whose `FILE_SIZE` is shorter than a header and summary is
`REMOTE_NOT_IRIS_FILE`; a request size whose least passes its most, a cache past what the build addresses, a byte count
to `on_received` that falls or passes the request's size, and a second call of a completion are
`REMOTE_FETCH_FAILED`, as is a tile `want_tiles` names that the slide does not have, with nothing changed; a wanted tile the cache has no room for is IFE's `ARENA_EXHAUSTED`, and the tile stays wanted.
An opening read that fails fails the open with the network function's own `Result`.
