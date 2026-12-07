# Remote Slides: the Phantom

A slide in an object store (Cloudflare R2, Amazon S3, Google Cloud Storage) or on a network share is read through
a **phantom**: a local stand-in for the whole file that answers tile reads from what has landed, plans the byte
ranges to fetch, and does no I/O itself. The caller brings its own transport, an engine, a binding or a server, so
Iris Slide holds no network library. This document follows a tile from a miss to its bytes on screen
([ARCHITECTURE D13](../development/ARCHITECTURE.md) holds the decision and its reasons).

**Status.** The phantom is being built in steps. Built and tested: the byte-order index (the tiles sorted by file
offset when the phantom opens, `src/IrisSlideByteOrderIndex.hpp`) and the fetch planner (`plan_fetch`,
`src/IrisSlideFetchPlan.hpp`). Planned, and described here as designed: opening a phantom, its tile table and
pending queue, the claim of a planned span, the reserved arena, landing a fetch, and the public reads.

- [Opening a phantom (designed)](#opening-a-phantom-designed)
- [A miss, the queue and one fetch (designed; the planner built)](#a-miss-the-queue-and-one-fetch-designed-the-planner-built)
- [A tile's states (designed)](#a-tiles-states-designed)
- [The tables and their mappings](#the-tables-and-their-mappings)
- [Planning a fetch](#planning-a-fetch)
- [The caller's transport](#the-callers-transport)

## Opening a phantom (designed)

The caller reads the first bytes of the file itself: the file header and, when the file has one, the
[Iris File Extension](https://github.com/Aptix-Bio/Iris-File-Extension)'s summary block right after it, which
names the byte range of every block a reader needs first, so a slide that carries the block opens in two requests. `create_phantom` reads
each metadata block with the Iris File Extension's generated readers, checks the bounds its reads depend on, and
sorts the encoded tiles by file offset once. The tiles' order is fixed for the file's life, so the sorted order is
a plain array written once at open, and every thread reads it without synchronization.

## A miss, the queue and one fetch (designed; the planner built)

A read never waits. A tile that has not landed is reported as not resident, as a value, and queued once; a fetch
thread of the caller's takes it from the queue, the phantom plans the range around it, and the caller's transport
fetches that range straight into the phantom's arena.

```mermaid
sequenceDiagram
    autonumber
    participant V as Viewer (an engine such as Iris-Core)
    participant T as Phantom tile table
    participant Q as Pending queue
    participant F as Fetch thread and fetch (the caller's)
    participant P as Phantom fetch_missing, plan_fetch
    participant A as Phantom arena
    participant S as Object store or share
    Note over T,P: at open: the tiles sorted by file offset (built)
    V->>T: get_slide_tile(tile 1234)
    T-->>V: not resident (a value, no wait)
    T->>T: compare-and-swap FREE to WANTED (only the winner queues it)
    T->>Q: push tile 1234
    Note over V: the viewer draws a coarser layer meanwhile
    F->>Q: pop tile 1234
    F->>P: fetch_missing(tile 1234, fetch), fetch the caller's callable
    P->>T: still WANTED? (another fetch is getting it: return, and the thread pops the next)
    P->>P: plan_fetch: read toward the file's start and its end within the window's most, stopping before a GETTING or RESIDENT tile
    P->>P: the side with more wanted tiles sizes the span, then the other side's that still fit, and short of the window's least the free tiles beside it (built)
    P->>T: claim each tile of the span, compare-and-swap to GETTING (a claim lost shrinks the span)
    P->>A: reserve exactly the span's bytes
    A-->>P: the reserved region
    P->>F: fetch(the file range, the reserved region, the window's identity and generation), called inline and not kept
    F->>S: one GET, Range bytes=offset to offset+size-1
    S-->>A: the reply written straight into the reserved region
    F->>T: land(window, result)
    T->>T: cut the span into tiles, check each tile frame, refuse a stale generation
    T->>T: publish each arena offset, then GETTING to RESIDENT (every tile in the window is kept)
    Note over T,Q: a failed or stale read: its tiles turn WANTED again and are queued again
    V->>T: get_slide_tile(tile 1234) on a later frame
    T-->>V: the resident bytes, decoded by read_slide_tile
```

## A tile's states (designed)

Every change of state is one compare-and-swap, so no thread waits on another; a thread that loses a claim moves on.

```mermaid
stateDiagram-v2
    [*] --> FREE: phantom opened
    FREE --> WANTED: a read misses it, queued once
    FREE --> GETTING: inside another tile's planned span
    WANTED --> GETTING: a fetch claims it
    GETTING --> RESIDENT: landed, its frame checked, its generation current
    GETTING --> WANTED: read failed or stale, queued again
    RESIDENT --> [*]: the arena freed with the last owner
```

## The tables and their mappings

Two numberings index everything. A **tile index** is IFE's global tile index, the tile's place in the file's tile
table, the same for every reader of the file. A **rank** is the tile's place among the encoded tiles in file-byte
order, fixed at open. A tile IFE records as not encoded (`NULL_TILE`) has a tile index and no rank.

| Table | Indexed by | Holds | Written | Status |
|---|---|---|---|---|
| Tile entries | tile index | the file offset and size of the tile's stream | at open, from IFE's tile table | built |
| `rank_of` | tile index | the tile's rank, or `NOT_ENCODED` | at open | built (`ByteOrderIndex`) |
| `tile_at` | rank | the tile index at that rank | at open | built (`ByteOrderIndex`) |
| Leaves | leaf index | the first and last rank, the file offset and the size | at open | built (`ByteOrderIndex`) |
| States | tile index | one atomic byte: FREE, WANTED, GETTING or RESIDENT | by compare-and-swap, as reads miss and fetches claim and land | designed (`TileState` built) |
| Arena offsets | tile index | where the tile's bytes sit in the phantom's arena | by `land`, before the state turns RESIDENT | designed |

```mermaid
flowchart LR
    T["tile index"] -->|"tile entries"| E["file offset, size"]
    T -->|"rank_of"| R["rank"]
    R -->|"tile_at"| T
    R -->|"leaf_of"| L["leaf"]
    T -->|"states"| S["FREE, WANTED, GETTING, RESIDENT"]
    T -->|"arena offsets"| A["arena offset"]
```

Only the states and the arena offsets change after open. The planner walks ranks, reading a tile's state as
`states[tile_at(rank)]`. `land` stores a tile's arena offset and then its RESIDENT state with release ordering, so a
reader that loads RESIDENT with acquire ordering sees the offset.

## Planning a fetch

`plan_fetch` (built) plans the span one range request fetches for a tile taken from the queue:

- It reads each side of the tile, toward the start of the file and toward its end, as far as the window's most
  reaches (the caller's bytes per request, given once when the phantom opens), stopping before a tile another fetch
  is getting or the phantom already has (GETTING or RESIDENT): everything past such a tile is another fetch's,
  finished or in flight, so a span is one run of tiles still to fetch.
- It chooses the side with more wanted tiles (on a tie, the side whose wanted tiles lie nearer; on a tie again,
  the end of the file), spans to that side's farthest wanted tile, then takes the other side's wanted tiles that
  still fit.
- A span shorter than the window's least then takes the free tiles beside it, the chosen side first, so a round
  trip is not spent on one small tile; it stops where the walk stops. Tiles between wanted ones are fetched and kept,
  since one request costs less than two.

The sorted tiles are also packed into leaves, runs of tiles whose bytes lie next to each other within the window.
A span runs across leaf boundaries: the planner reads the sorted order itself.

**What decides the number of requests is the file's order.** On a simulated slide of 200,000 tiles of 4 to 24 KiB,
with 2,000 views of 8 × 5 tiles, a window of 128 KiB took 13.1 requests a view when the encoder's threads wrote the
tiles shuffled in runs of 16, and 5.8 when the tiles were written row by row. Planning took 50 to 130 nanoseconds a
fetch.

## The caller's transport

`fetch` is a callable the caller passes in and the phantom calls inline with the window: the file range, the
reserved region as `std::span<std::byte>`, and the window's identity with a generation. The phantom keeps no copy
of it, so a shared object holds no callback. The caller reads the range into the region with its own transport
(HTTP, a file read on a share) and calls `land(window, result)`.

One window is one request: object stores do not serve several ranges in one request
([Amazon S3](https://docs.aws.amazon.com/AmazonS3/latest/API/API_GetObject.html),
[Google Cloud Storage](https://docs.cloud.google.com/storage/docs/xml-api/reference-headers)). The reply's length
is known from the tile table, so the region is reserved before the request is sent and no writer waits.
