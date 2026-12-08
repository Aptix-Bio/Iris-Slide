# Remote Slides

Iris Slide reads a slide kept in a remote object store (Cloudflare R2, Amazon S3, Google Cloud Storage) via a
streaming protocol. A scheduler works out the byte ranges needed and keeps them in a local slide cache, from which
tiles are read as if the slide were on disk.

> [!NOTE]
> Iris Slide's remote slide support contains no network I/O of its own: the calling application manages its network
> connections and supplies a *network function* that reads each range. Only the Python binding supplies one, built on
> the standard Python library.

The public calls are in [`include/IrisSlideRemote.hpp`](../include/IrisSlideRemote.hpp); the decision and its reasons
are D13 in [ARCHITECTURE](../development/ARCHITECTURE.md).

- [Using Remote Slides](#using-remote-slides)
  - [Pseudo Code](#pseudo-code)
  - [C++ Remote API](#c-remote-api)
  - [Python Remote API](#python-remote-api)
  - [JavaScript Remote API](#javascript-remote-api)
- [How a remote read works](#how-a-remote-read-works)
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
IrisSlide::drain_on_received_callbacks(slide, [](std::span<const IrisSlide::ReceivedTile> tiles) noexcept {
    for (const auto& [layer, tile] : tiles) redraw(layer, tile);
});
```

| Call | Does |
|---|---|
| `open_remote_slide(info, network_fn, slide)` | reads the structure through `network_fn` and returns once it has arrived, as `open_slide` reads a local file |
| `fetch_tiles(slide, network_fn, requested)` | hands `network_fn` the next request for queued tiles; `requested` is false when none is left |
| `drain_on_received_callbacks(slide, on_tiles_received)` | calls `on_tiles_received` on your thread with the tiles that arrived since the last drain |

`RemoteSlideOpenInfo`: `source` (the name your network function reads, handed back in every request), `context`,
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
```

`open_remote_slide` also takes `request_least` and `request_most` (a fixed request size, both or neither), `capacity`
and `codec_context`. An exception your network function raises comes out of `fetch_tiles`, and the request is asked
for again.

### JavaScript Remote API

Not yet in this form. Today the npm module opens a hosted slide with `openIrisSlide(url)` (after
`validateFileStructure(url)`) and `getSlideTile(layer, tile)` fetches each tile with its own range request; see the
[README](../README.md#reading-slides). The remote API above, with the browser's `fetch()` as the network function, is
planned for it.

## How a remote read works

Once the slide is open, each read goes through five steps:

1. **A read queues the tile it wants.** A read of a tile the cache does not hold yet returns at once, saying the tile
   is not readable yet (`TileReadInfo::resident` false), and the tile is queued, once however many reads ask for it.
2. **The queue is drained using the file's cached structure.** The file's structure is cached locally, so the byte
   ranges and the best range to fetch are worked out locally.
3. **A scheduler builds a request.** A request is one byte range of the remote file: a run of queued tiles around the
   oldest one, sized from the link's measured bandwidth and round trip.
4. **The bytes arrive straight into the local cache and are cut into tiles as they come.** Each time the network
   function reports how many bytes are in, every tile whose bytes are all there is checked and becomes readable,
   before the rest of the reply arrives.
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

No caller code runs on the network function's thread, so nothing slows the thread reading the socket (decided
2026-12-08).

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

**Failures and retries.** A request fails when its read errs, its reply is cut short, its completion is dropped, or a
tile frame it carries is refused. The tiles that arrived stay readable; the rest are asked for again, before any new
tile, into the cache bytes the request already reserved, so a failing link uses no more memory. A refused frame retries
that tile alone.

**The cache.** One memory reservation that costs only the pages written: the file's structure at its own offsets, so
IFE's Parser reads it in place, then one 64-bit state word per tile, then each request's tiles. Tiles stay until the
slide's last owner lets it go; `capacity` bounds them. A tile's state changes by one atomic compare-and-swap or release
store, so no reader or fetch waits on another.

**Z-stacked tiles.** Each is one AV1 stream with IFE's tile frame before it, fetched and checked whole.

**Refusals.** Every refusal names the source. A header, summary, tile table or tile entry IFE's checks refuse returns
IFE's own domain and code, as a local open does. A header whose `FILE_SIZE` is shorter than a header and summary is
`REMOTE_NOT_IRIS_FILE`; a request size whose least passes its most, a cache past what the build addresses, a byte count
to `on_received` that falls or passes the request's size, and a second call of a completion are
`REMOTE_FETCH_FAILED`; a wanted tile the cache has no room for is IFE's `ARENA_EXHAUSTED`, and the tile stays wanted.
An opening read that fails fails the open with the network function's own `Result`.
