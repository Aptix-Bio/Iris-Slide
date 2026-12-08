# Remote Slides: the Phantom

A slide in an object store (Cloudflare R2, Amazon S3, Google Cloud Storage) or on a network share is read through
a **phantom**: a local stand-in for the whole file that asks for the byte ranges it needs, answers tile reads from
what has landed, and does no I/O itself. The caller brings the transport, so Iris Slide's C++ library holds no
network library; the Python binding brings one built on the standard library. This document follows a remote slide
from its first request to a tile on screen ([ARCHITECTURE D13](../development/ARCHITECTURE.md) holds the decision
and its reasons; the public calls are in [`include/IrisSlidePhantom.hpp`](../include/IrisSlidePhantom.hpp)).

- [Opening a remote slide](#opening-a-remote-slide)
- [The transport's contract](#the-transports-contract)
- [Opening: two requests, or three](#opening-two-requests-or-three)
- [A miss, the queue and one window](#a-miss-the-queue-and-one-window)
- [One arena, two layers](#one-arena-two-layers)
- [A tile's states](#a-tiles-states)
- [Z-stacked tiles](#z-stacked-tiles)
- [The tables and their mappings](#the-tables-and-their-mappings)
- [Planning a window](#planning-a-window)
- [Sizing a window from the link](#sizing-a-window-from-the-link)
- [What is refused](#what-is-refused)

## Opening a remote slide

Most callers open a remote slide as they open a local one, and the phantom stays out of sight. In Python:

```python
from Iris import Slide

slide = Slide.open_remote_slide("https://examples.iris.aptix.bio/decode-goldens/iris/grid_8x8.jpeg.iris")
pixels, info = slide.read_tile(3, 0)                          # waits for the tile to be fetched
slide.read_tile(3, 1, callback=lambda future: show(*future.result()))   # returns at once
slide.async_read_tile(3, 2, lambda future: show(*future.result()))      # the same call, callback first
```

`open_remote_slide` takes an HTTP or HTTPS URL (another scheme raises `ValueError`) and the file's length from a HEAD
request, makes a phantom and fetches its first two ranges;
its reads then wait for their tiles, fetching through the module's HTTP transport (`Iris/remote.py`, range requests
with the standard library's `http.client`). Each thread keeps one connection to each host, since a request on a new
connection first pays the TCP and TLS handshakes: two of the three round trips each request to the hosted test slides
took. A kept connection the host closed while idle is replaced once, since a range GET changes nothing on the host;
the transport follows no redirect and no proxy setting. Its windows are sized from the link unless `window_least`
and `window_most` are both given ([Sizing a window from the link](#sizing-a-window-from-the-link)). Given a callback, a read runs on a thread pool and returns at once, and the callback receives the
read's future. The JavaScript binding reads remote slides through its own `fetch()` reader today and moves onto the
phantom with the WASM binding's work (WasmBinding_16). A caller with a transport of its own, an engine such as
Iris-Core or a server, drives the phantom directly, as the rest of this document describes.

## The transport's contract

The phantom hands each range it needs to the caller's `fetch`, a callable that takes a `FetchRequest` and throws
nothing, as an asynchronous I/O library hands a buffer and a completion handler to a read (Boost.Asio's
`async_read`, for one). The request carries:

| Field | What it is |
|---|---|
| `source` | the remote file as `PhantomDesc::source` named it (a URL, an object key), so one transport serves every phantom |
| `range` | the file bytes to read: `offset` and `size` |
| `destination` | exactly `range.size` bytes of the phantom's arena, where the reply goes |
| `tiles` | the encoded tiles a window carries, for the transport's own accounting; 0 for the opening's requests |
| `complete` | a move-only `FetchCompletion`, called once when the bytes are written or the read failed |

The transport's duties are these. It writes `range.size` bytes of `source` from `range.offset` into `destination`,
then calls `complete(Iris::Result::success())`; if the read fails, it calls `complete` with its own failure, and the
phantom asks for the range again. It may complete before `fetch` returns or later, on any thread, so long as its
writes happen before its call. A completion destroyed without being called completes as failed, so a dropped
request is asked for again; a second call is refused. The completion holds the phantom, which lives while a request
is in flight; the phantom holds no callback, so the ownership web stays acyclic.

```cpp
IrisSlide::Phantom phantom;
IrisSlide::create_phantom({.source = url, .file_size = size}, phantom);   // nothing read yet
bool requested = true;
while (requested)   // a fetch thread; it waits on its own signal when nothing is requested
    IrisSlide::fetch_missing(phantom, [](IrisSlide::FetchRequest&& request) noexcept {
        http_get_range(request.source, request.range, request.destination, std::move(request.complete));
    }, requested);
IrisSlide::Slide slide;
IrisSlide::get_phantom_slide(phantom, slide);   // the Slide, once the structure has landed
```

`fetch_missing` takes the phantom's next request and calls `fetch` inline; `requested` says whether it did. The
requests come in order, and every one is the same type:

1. the file header and IFE's file summary after it, `FILE_HEADER` and `FILE_SUMMARY` sizes from byte 0;
2. once they land, the span of blocks the summary names, from the first of them to the file's end; for a slide
   written without the summary, the span from the first of the two blocks the header names (the tile table and the
   metadata), then the blocks the tile table names below it (the tile offsets, the layer extents and the cipher);
3. once that lands, windows of tiles that reads found missing.

One window is one request: object stores do not serve several ranges in one request
([Amazon S3](https://docs.aws.amazon.com/AmazonS3/latest/API/API_GetObject.html),
[Google Cloud Storage](https://docs.cloud.google.com/storage/docs/xml-api/reference-headers)).

## Opening: two requests, or three

```mermaid
sequenceDiagram
    autonumber
    participant C as caller's fetch thread and transport
    participant P as Phantom
    participant A as arena (one VMA)
    participant S as object store
    C->>P: create_phantom(source, file size, window)
    P->>A: reserve the arena, IFE's Builder claiming from the file's end
    C->>P: fetch_missing(phantom, fetch)
    P->>C: fetch(header and summary, at arena offset 0)
    C->>S: GET bytes=0-151
    S-->>A: written at the bytes' own offsets
    C->>P: complete(success)
    P->>P: IFE's checks of the header and summary, then the span of blocks they name
    C->>P: fetch_missing(phantom, fetch)
    P->>C: fetch(the structure, at its own offset in the arena)
    C->>S: GET bytes=first block to the end
    S-->>A: written at the bytes' own offsets
    C->>P: complete(success)
    P->>A: each tile entry kept as the reference upstream, then set to NULL_TILE in the cache
    P->>P: IFE's Parser lifts the cache, the Slide is made and the tiles sorted by file offset
    C->>P: get_phantom_slide(phantom)
    P-->>C: the Slide
```

Only one opening request is in flight at a time: a `fetch_missing` called meanwhile asks for nothing. A slide written
without IFE's file summary (every slide encoded before it) opens the same way in one more request: the header names
only the tile table and the metadata, so the second request runs from the first of them to the end, and the tile
table found there names the tile offsets, layer extents and cipher just below it, which the third request fetches.
The 50 MB test slide `test-slides/htj2k_rpcl.av1.iris`, as hosted before its re-encode with the summary, opened so in
1.2 s over HTTP: 152 bytes, then 145 KB, then 1.2 MB; re-encoded, it opens in two requests in 0.7 s. The span of
blocks runs from the first block the summary names to the file's end, so it also holds the blocks those reach that
the summary does not list: attributes, associated images, annotations and the clinical stream, all of which the
encoder writes after the tiles (ARCHITECTURE §3 row 20).

## A miss, the queue and one window

A read never waits in the C++ library. A tile that has not landed is a success that says so
(`TileReadInfo::resident` and `TileGetInfo::resident` false, nothing read, `bytes` and `z_planes` 0), and the tile is
queued once. The earlier `read_slide_tile`, which returns a buffer and no `Result`, refuses such a tile with a
message saying it is queued.

```mermaid
sequenceDiagram
    autonumber
    participant V as Viewer (an engine such as Iris-Core)
    participant T as Phantom tile table
    participant Q as Pending queue (Iris::FIFO::Queue)
    participant F as Fetch thread and transport (the caller's)
    participant P as Phantom fetch_missing, plan_fetch
    participant A as Phantom arena
    participant S as Object store or share
    V->>T: read_tile(layer 3, tile 12)
    T->>T: compare-and-swap FREE to WANTED (only the winner queues it)
    T->>Q: push the tile
    T-->>V: resident false, a value, no wait
    Note over V: the viewer draws a coarser layer meanwhile
    F->>P: fetch_missing(phantom, fetch)
    P->>Q: pop the oldest wanted tile and claim it, WANTED to GETTING
    P->>P: plan_fetch around it, within the window's least and most
    P->>T: claim the plan's tiles outward by compare-and-swap to GETTING, a lost claim ending that side
    P->>A: IFE's Builder claims exactly the window's bytes, past every earlier claim
    P->>F: fetch(request), inline
    F->>S: one GET, Range bytes=offset to offset+size-1
    S-->>A: the reply, straight into the claimed region
    F->>P: request.complete(result)
    P->>T: each tile's frame checked (Z-stacked layers), then its arena offset and planes stored with RESIDENT, release
    Note over T,Q: after a failed read or a refused frame the window's tiles turn WANTED again and are queued again
    V->>T: read_tile(layer 3, tile 12) on a later frame
    T-->>V: decoded from the landed bytes
```

## One arena, two layers

The phantom keeps everything in one arena, an `Iris::Memory` reservation that costs only the pages written
(`MAP_NORESERVE`, `SEC_RESERVE`), and places bytes in it with IFE's Builder over that memory. The cached file's
range is committed when the phantom is made, so a byte no request fetched reads as zero on every platform, where a
Windows page never committed would fault; on Windows this charges the file's size to the commit limit, and elsewhere
it is free:

| Arena range | Holds | Written by |
|---|---|---|
| `[0, file size)` | the cached remote: the header and summary at 0 and the structure at its own offset, as the file holds them; the tile entries set to `NULL_TILE` | the opening requests, then the structure's completion |
| just past the cache | the phantom's tile table: one 64-bit state word per tile, in room for the most a file of its size can need, only the pages it uses committed | the structure's completion |
| each of the Builder's claims, past the table's room | one landed window, its tiles' streams back to back; the room for them is exactly the capacity | the transport, then the window's completion |

```mermaid
flowchart LR
    subgraph arena["the phantom's arena (one Iris::Memory)"]
        H["header and summary<br/>at 0"] --- G["(never written: the file's tiles)"] --- B["structure blocks<br/>at their own offsets"] --- TT["tile table<br/>past the cache"] --- W1["window"] --- W2["window"] --- MORE["..."]
    end
    P["IFE's Parser<br/>(borrows [0, file size))"] --> H
    P --> B
    TT -->|"RESIDENT: arena offset"| W1
```

The cached remote sits at the file's own offsets so IFE's Parser lifts it in place, with no second reader of the
layout; its tile entries are `NULL_TILE`, which IFE's lift passes over, since the tiles' bytes land past the cache.
Windows land one after another from the Builder's head, sequentially: an arena of the file's size with every
window at its file offset committed 1.6 to 7.9 % more memory on 4 KiB pages and 5.9 to 29.7 % more on 16 KiB pages
over scattered views of a simulated slide, and on wasm32, where Emscripten's `mmap` allocates, it would allocate
the whole file at open. Every landed tile stays until the phantom's last owner lets it go; `PhantomDesc::capacity`
bounds the bytes kept for tiles, and a full arena refuses further windows naming both sizes. A window whose read failed
gives back none of the bytes it claimed: the head only moves forward, so its retry claims anew, and a transport that
fails often spends the capacity on failed attempts as well as on landed tiles.

## A tile's states

Every change of state is one compare-and-swap or, for a window's own tiles, one store, so no thread waits on
another; a thread that loses a claim moves on.

```mermaid
stateDiagram-v2
    [*] --> FREE: the structure landed
    FREE --> WANTED: a read misses it, queued once
    FREE --> GETTING: inside another tile's planned window
    WANTED --> GETTING: a fetch claims it
    GETTING --> RESIDENT: landed, its frame checked
    GETTING --> WANTED: the read failed or the frame was refused, queued again
    RESIDENT --> [*]: the arena freed with the last owner
```

A tile's state is one 64-bit word in the arena, read and written through `std::atomic_ref`: the state in its low
two bits; while GETTING, the claiming window's identity above them; once RESIDENT, the tile's focal planes in the
next 16 bits and its arena offset above those. One acquire load therefore gives a reader everything it needs, and
the window's completion publishes the landed bytes with one release store. FREE is 0, which the arena's fresh pages
hold.

## Z-stacked tiles

A Z-stacked tile is one AV1 stream: its focal planes are the stream's successive frames, as a video codec codes the
frames of a video, so a tile is fetched, landed and decoded whole, and a read names the plane it decodes. Just
before each such stream the file holds IFE's **tile frame** (the `TILE_PIXEL_DATA` block, laid backward from the
stream's first byte), a short header recording the tile's global index and its plane count; the word frame there is
IFE's, and the AV1 stream's own frames are the planes inside it. A window that starts on a Z-stacked tile therefore
starts at its tile frame, ahead of the stream by the block's size, and the window's completion checks each Z-stacked tile's frame with IFE's own
check (`tile_frame_error`) over the arena shifted so the stream sits at its file offset, which the frame records. A
frame refused (bytes landed one off, say) turns the window's tiles WANTED again, and the completion's failure names
the tile.

## The tables and their mappings

Two numberings index everything. A **tile index** is IFE's global tile index, the tile's place in the file's tile
table, the same for every reader of the file. A **rank** is the tile's place among the encoded tiles in file-byte
order, fixed at open. A tile IFE records as not encoded (`NULL_TILE`) has a tile index and no rank, and reads as
resident with nothing in it.

| Table | Indexed by | Holds | Written |
|---|---|---|---|
| Tile entries | tile index | the remote file offset and size of the tile's stream | at open, from the structure, before it is set to `NULL_TILE` |
| `rank_of` | tile index | the tile's rank, or `NOT_ENCODED` | at open (`ByteOrderIndex`) |
| `tile_at` | rank | the tile index at that rank | at open (`ByteOrderIndex`) |
| Leaves | leaf index | the first and last rank, the file offset and the size | at open (`ByteOrderIndex`) |
| State words | tile index | the state, and the window's identity or the planes and arena offset | by compare-and-swap as reads miss and fetches claim; by a window's completion |

```mermaid
flowchart LR
    T["tile index"] -->|"tile entries"| E["file offset, size"]
    T -->|"rank_of"| R["rank"]
    R -->|"tile_at"| T
    R -->|"leaf_of"| L["leaf"]
    T -->|"state words"| S["FREE, WANTED, GETTING with identity,<br/>RESIDENT with planes and arena offset"]
```

Only the state words change after open. The planner walks ranks, reading a tile's state as `states[tile_at(rank)]`.

## Planning a window

`plan_fetch` plans the span one request fetches for a tile taken from the queue:

- It reads each side of the tile, toward the start of the file and toward its end, as far as the window's most
  reaches (the bytes per request, `PhantomDesc::window`), stopping before a tile another fetch is getting or the
  phantom already has (GETTING or RESIDENT): everything past such a tile is another fetch's, finished or in flight,
  so a span is one run of tiles still to fetch.
- It chooses the side with more wanted tiles (on a tie, the side whose wanted tiles lie nearer; on a tie again,
  the end of the file), spans to that side's farthest wanted tile, then takes the other side's wanted tiles that
  still fit.
- A span shorter than the window's least then takes the free tiles beside it, the chosen side first, so a round
  trip is not spent on one small tile; it stops where the walk stops. Tiles between wanted ones are fetched and kept,
  since one request costs less than two.

The phantom then claims the plan's tiles outward from the popped one; a claim lost to another fetch ends that side,
so the window shrinks to the tiles won.

**What decides the number of requests is the file's order.** On a simulated slide of 200,000 tiles of 4 to 24 KiB,
with 2,000 views of 8 × 5 tiles, a window of 128 KiB took 13.1 requests a view when the encoder's threads wrote the
tiles shuffled in runs of 16, and 5.8 when the tiles were written row by row. Planning took 50 to 130 nanoseconds a
fetch.

## Sizing a window from the link

A window should take about as long in transfer as in waiting for its first byte: a smaller one spends most of its
time waiting, and a larger one adds memory and bytes without saving a round trip. That size is the link's
bandwidth-delay product, which no fixed window matches across links. On the hosted test slide (248 ms a request),
reading a 16 × 16-tile view one tile at a time took 29 requests and 8.1 s with a window of 64 to 256 KiB, 6 and
3.0 s with 1 to 4 MiB, and 2 and 1.9 s with 4 to 16 MiB, against 2.7 s to download the whole 50 MB file; a store on
the same machine answers in about a millisecond, where 64 KiB already fills the round trip.

A phantom given no window (`PhantomDesc::window` empty, the bindings' default) therefore measures the link. It times
each request from hand-out to completion and keeps two measures, each moved by compare-and-swap: the shortest time
any request took, and the most bytes per second any moved. A window's least is twice their product, between
`LINK_WINDOW_FLOOR` (64 KiB) and `LINK_WINDOW_CEILING` (16 MiB), and its most `LINK_WINDOW_SPREAD` (4) times that.
Where the round trip outlasts the transfers, each window moves about twice the bytes of the one before in about the
same time, so the next is about twice as large, until a window spends about as long in transfer as in waiting: the
bandwidth-delay product. The opening's requests seed both measures. A transport that holds a request before reading
it is timed with the hold, so its windows come out larger. A window given in `PhantomDesc` is used as given. Either
is held to the room left for tiles (`PhantomDesc::capacity`), so a full arena refuses only a wanted tile that does not
fit, never the free tiles a least would pad it with.

## What is refused

| Refused | When | Result |
|---|---|---|
| a file shorter than a file header | `create_phantom` | `REMOTE_NOT_IRIS_FILE`, naming its size |
| a window given whose least passes its most, or whose most is 0 | `create_phantom` | `REMOTE_FETCH_FAILED`, naming both |
| an arena past what the build addresses | `create_phantom` | `REMOTE_FETCH_FAILED`, naming the sizes |
| bytes that are not an Iris file header | the header's completion | IFE's own Result (`IRIS_FILE_EXTENSION`), the source named |
| a header whose `FILE_SIZE` is not the store's length | the header's completion | `REMOTE_VALIDATION_FAILED`, naming both |
| a file summary past the first request | the header's completion | `REMOTE_VALIDATION_FAILED` |
| a header, summary, tile table, tile offsets array or metadata IFE's checks refuse | the completions | IFE's domain, the `FileError` of the check (`BAD_VALIDATION`, `OUT_OF_BOUNDS`, …), naming the block and field |
| a tile entry inside the header or past the file | the structure's completion | IFE's `BAD_TILE_ENTRY`, as IFE's lift gives it, naming the tile, its offset and size |
| a structure IFE's lift refuses | the structure's completion | IFE's own Result (D12) |
| a tile frame refused | a window's completion | IFE's `BAD_TILE_ENTRY`, naming the tile; its window asked for again |
| a wanted tile the arena has no room for | `fetch_missing` | IFE's `ARENA_EXHAUSTED` (its Builder refused the claim), naming the window's size and the bytes kept for tiles; its tiles stay wanted |
| a summary naming no block past the first request | the header's completion | `REMOTE_VALIDATION_FAILED` |
| a second call of a completion | the completion | `REMOTE_FETCH_FAILED` |

A refusal of the header or the structure is the phantom's for good: `fetch_missing` and `get_phantom_slide`
return it from then on. Every refusal names the source. A failed read, or a frame refused, turns every tile of its
window WANTED again, those that came only to fill it included. A fault IFE's rules define reaches the caller
under IFE's domain and code, as a local slide's open returns it (D12): where IFE returns a `Result` (the header
check, the Parser's lift) the phantom returns it as it came, and for a generated block check, whose mapping to a
`Result` IFE keeps inside its module, the phantom gives the `FileError` named as the check is (`Check::OUT_OF_BOUNDS`
is `FileError::OUT_OF_BOUNDS`), in a switch over every check, so a check IFE adds breaks the build until it is
named. The phantom's own checks are `SlideError`s.
