//
//  IrisSlidePhantom.cpp
//  Iris
//
//  A remote slide's phantom (ARCHITECTURE D13, PhantomSlide_20): the requests it hands the caller's
//  transport and what each completion lands. The layout comes from IFE alone (D1, amended by D13):
//  the header, summary and tile entries are read with IFE's generated readers, the entries set to
//  NULL_TILE through IFE's generated field offsets, the structure lifted by IFE's Parser over the
//  arena, and each landed tile frame checked with IFE's own check.
//
#include "IrisSlidePhantomPriv.hpp"

#include <algorithm>
#include <array>
#include <initializer_list>
#include <bit>
#include <chrono>
#include <climits>
#include <limits>
#include <new>
#include <ratio>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>

#include "IFE_Builder.hpp"
#include "IFE_Bytes.hpp"
#include "IFE_Primitives.hpp"

namespace IrisSlide {
namespace {
namespace blocks = Iris::File::blocks;
using Iris::File::constants::NULL_OFFSET;
using Iris::File::constants::NULL_TILE;
using Iris::File::Abstraction::TileEntry;
using Kind = detail::Request::Kind;

// RTM Phantom_01
/// The first request: the file header and IFE's file summary, which IFE's Builder places right after
/// the header so a remote reader opens a slide in two requests (ARCHITECTURE X10).
constexpr Iris::File::Size HEADER_AND_SUMMARY = blocks::FILE_HEADER::header_size + blocks::FILE_SUMMARY::header_size;
/// The shortest file that can be an Iris file: a header of IFE 1.0, the first version.
constexpr Iris::File::Size SHORTEST_HEADER = blocks::FILE_HEADER::header_size_at(blocks::FILE_HEADER::since);

// RTM Phantom_04
/// A request sized from the link takes about this many of the quickest request's times: one waiting
/// for its first byte and one in transfer (LINK_REQUEST_FLOOR).
constexpr double REQUEST_IN_QUICKEST_TIMES = 2.0;
/// A bound on the rate a request is noted at, in bytes per second, far past any link's, so a request
/// timed at a nanosecond converts to the rate's integer within range.
constexpr double FASTEST_RATE = 0x1p62;

// RTM Phantom_03
/// A tile's state word: one std::uint64_t per tile in the phantom's arena, read and written through
/// std::atomic_ref, so one acquire load gives a reader everything it needs. The TileState is in the
/// low two bits; while GETTING, the claiming request's identity is above them; once RESIDENT, the
/// tile's focal planes are in the next 16 bits and its offset in the arena above those. FREE is 0,
/// which is what the arena's fresh pages hold.
constexpr unsigned STATE_BITS = 2;
constexpr unsigned PLANES_BITS = 16;
constexpr unsigned OFFSET_SHIFT = STATE_BITS + PLANES_BITS;
constexpr std::uint64_t STATE_MASK = (std::uint64_t {1} << STATE_BITS) - 1;
constexpr std::uint64_t PLANES_MASK = (std::uint64_t {1} << PLANES_BITS) - 1;
/// The arena offsets a RESIDENT word holds: below 2^46 bytes (64 TiB), so the arena is kept below it.
constexpr std::uint64_t ARENA_LIMIT = std::uint64_t {1} << (64 - OFFSET_SHIFT);

constexpr std::uint64_t word_of(TileState state) noexcept { return static_cast<std::uint64_t>(state); }
constexpr TileState state_in(std::uint64_t word) noexcept { return static_cast<TileState>(word & STATE_MASK); }
constexpr std::uint64_t getting(std::uint64_t identity) noexcept
{
    return word_of(TileState::GETTING) | identity << STATE_BITS;
}
constexpr std::uint64_t resident(std::uint16_t planes, Iris::File::Offset at) noexcept
{
    return word_of(TileState::RESIDENT) | std::uint64_t {planes} << STATE_BITS | at << OFFSET_SHIFT;
}
constexpr std::uint16_t planes_in(std::uint64_t word) noexcept { return static_cast<std::uint16_t>(word >> STATE_BITS & PLANES_MASK); }
constexpr Iris::File::Offset offset_in(std::uint64_t word) noexcept { return word >> OFFSET_SHIFT; }

/// Where a tile entry's OFFSET field lies, and its width: IFE generates no store for one field, so the
/// entry is set to NULL_TILE with IFE's own 40-bit store, which this ties to the field's generated size.
constexpr Iris::File::Size TILE_ENTRY_OFFSET = blocks::TILE_OFFSETS::TILE_OFFSET::offset::OFFSET;
static_assert(blocks::TILE_OFFSETS::TILE_OFFSET::size::OFFSET * CHAR_BIT == std::bit_width(Iris::File::U40_MAX),
              "store_u40 writes exactly the OFFSET field IFE generates");

/// Where the phantom's tile table lies: the cached file's end, rounded up so the table is aligned for
/// std::atomic_ref. IFE's Builder claims the requests' room past the table's bound.
constexpr Iris::File::Offset claims_from(Iris::File::Size file_size) noexcept
{
    constexpr Iris::File::Size ALIGN = std::atomic_ref<std::uint64_t>::required_alignment;
    return (file_size + ALIGN - 1) / ALIGN * ALIGN;
}
/// The most a phantom's tile table can take: a state word for each tile entry the file has room for.
constexpr Iris::File::Size table_bound(Iris::File::Size file_size) noexcept
{
    return file_size / blocks::TILE_OFFSETS::TILE_OFFSET::entry_size * sizeof(std::uint64_t);
}

Iris::Memory reserve_arena(Iris::File::Size bytes)
{
    Iris::Memory arena;
    const Iris::Result made = Iris::create_memory({.capacity = static_cast<std::size_t>(bytes)}, arena);
    if (made.failed()) throw std::runtime_error("its arena of " + std::to_string(bytes) + " bytes was not reserved: " + made.message);
    return arena;
}

// RTM Phantom_01, Phantom_05
/// The FileError IFE gives a failed generated check (D12): IFE's Check and FileError name the same
/// faults one to one, and IFE keeps its own mapping (to_result) inside its module, so the phantom
/// forwards a check IFE made under the FileError of the same name. Exhaustive, with no default: a
/// check IFE adds breaks this build until it is named here.
Iris::File::FileError file_error_of(blocks::Check check) noexcept
{
    using blocks::Check;
    using Iris::File::FileError;
    switch (check) {
        case Check::OK:               break;   // a check that passed is no refusal; callers pass failed ones
        case Check::NOT_CONSTRUCTED:  return FileError::NOT_CONSTRUCTED;
        case Check::OUT_OF_BOUNDS:    return FileError::OUT_OF_BOUNDS;
        case Check::BAD_VALIDATION:   return FileError::BAD_VALIDATION;
        case Check::BAD_RECOVERY:     return FileError::BAD_RECOVERY;
        case Check::BAD_CONSTANT:     return FileError::BAD_CONSTANT;
        case Check::BAD_STRIDE:       return FileError::BAD_STRIDE;
        case Check::ARRAY_OVERRUN:    return FileError::ARRAY_OVERRUN;
        case Check::CYCLE:            return FileError::CYCLE;
        case Check::TOO_DEEP:         return FileError::TOO_DEEP;
        case Check::BAD_NESTED_VALUE: return FileError::BAD_NESTED_VALUE;
        case Check::CONFORMANCE:      return FileError::CONFORMANCE;
        case Check::PAYLOAD_OVERRUN:  return FileError::PAYLOAD_OVERRUN;
        case Check::VALUE_TOO_WIDE:   return FileError::VALUE_TOO_WIDE;
    }
    return Iris::File::FileError::UNRECOGNIZED_CHECK;
}

/// IFE's verdict on a block as a refusal names it: the block, the field, what was found and expected.
std::string status_text(const blocks::Status& status)
{
    return std::string(status.block) + "." + status.field + " at offset " + std::to_string(status.at) + " (found " +
           std::to_string(status.found) + ", expected " + std::to_string(status.expected) + ", IFE check " +
           std::to_string(static_cast<int>(status.code)) + ")";
}

/// The lowest of @p named that is not NULL_OFFSET, or @p above when none lies below it.
Iris::File::Offset lowest_named(std::initializer_list<Iris::File::Offset> named, Iris::File::Offset above) noexcept
{
    Iris::File::Offset lowest = above;
    for (const Iris::File::Offset at : named)
        if (at != NULL_OFFSET) lowest = std::min(lowest, at);
    return lowest;
}

// RTM Phantom_01
/// Why @p entry cannot be read through, or nullptr: it starts inside the file header or runs past the
/// file, as IFE's lift checks each entry. The phantom's own check, since the lift reads the cached
/// entries NULL.
const char* entry_error(const TileEntry& entry, Iris::File::Size file_size, Iris::File::Size header_end) noexcept
{
    if (entry.offset == NULL_TILE) return nullptr;
    if (entry.offset < header_end) return "starts inside the file header";
    // Never `offset + size <= file_size`: that sum can wrap.
    if (entry.offset > file_size || file_size - entry.offset < entry.size) return "runs past the end of the file";
    return nullptr;
}
} // namespace

Phantom_t::Phantom_t(const PhantomDesc& desc, Iris::File::Size arena_bytes) :
_context    (desc.context ? desc.context : std::make_shared<Context_t>(ContextCreateInfo {})),
_source     (desc.source),
_file_size  (desc.file_size),
_in_flight  (desc.in_flight),
_request_size     (desc.request_size),
_arena      (reserve_arena(arena_bytes)),
_builder    (Iris::File::Builder::create({.memory = &_arena, .head = claims_from(desc.file_size) + table_bound(desc.file_size)}))
{
    // The whole cache committed now, so every byte of it reads, as zeros where nothing was fetched:
    // a Windows anonymous arena faults on a page never committed (IrisMemory.hpp), and a hostile
    // offset may point into the gap the requests leave. A no-op on POSIX; the Builder commits its claims.
    _arena.commit(0, _file_size);
}

Phantom_t::Opened::Opened(std::vector<TileEntry>&& remote_tiles, Iris::File::Size request_most, std::span<std::uint64_t> state_words,
                          const Context& context, const Iris::File::Parser& parser, Phantom_t* phantom) :
remote  (std::move(remote_tiles)),
index   (remote, request_most),
states  (state_words),
slide   (context, parser, phantom)
{
}

// RTM Phantom_04
void Phantom_t::next(const Phantom& self, FetchRequest& request)
{
    const Stage stage = _stage.load(std::memory_order_acquire);
    switch (stage) {
        case Stage::HEADER_WANTED:
            return request_opening(self, stage, Stage::HEADER_GETTING, Kind::HEADER,
                                   {.offset = 0, .size = std::min(HEADER_AND_SUMMARY, _file_size)}, request);
        case Stage::STRUCTURE_WANTED:
            return request_opening(self, stage, Stage::STRUCTURE_GETTING, Kind::STRUCTURE, _structure, request);
        case Stage::HEADER_GETTING:
        case Stage::STRUCTURE_GETTING:
            return;   // one opening request at a time, and no tile is wanted before the slide opens
        case Stage::OPEN:
            return request_tiles(self, request);
        case Stage::REFUSED:
            throw ResultFailure(_refusal);
    }
}

void Phantom_t::request_opening(const Phantom& self, Stage wanted, Stage getting, Kind kind, ByteRange range,
                                FetchRequest& request)
{
    // Lost to another thread's fetch_missing, which asks for it instead.
    if (!_stage.compare_exchange_strong(wanted, getting, std::memory_order_acq_rel)) return;
    request = {.source = _source, .range = range, .destination = destination(range.offset, range.size),
               .complete = FetchCompletion(self, {.kind = kind, .range = range, .at = range.offset,
                                                  .sent = std::chrono::steady_clock::now()})};
}

// RTM Phantom_04
void Phantom_t::request_tiles(const Phantom& self, FetchRequest& request)
{
    Opened& opened = *_opened;
    // The oldest wanted tile this fetch claims; one landed or claimed by another fetch since it was
    // queued is passed over.
    Iris::FIFO::Queue<Iris::TileIndex>::Consumer wanted(_wanted);
    std::optional<Iris::TileIndex> popped = wanted.pop();
    std::uint64_t identity = 0;
    for (; popped; popped = wanted.pop()) {
        identity = _fetches.fetch_add(1, std::memory_order_relaxed) + 1;
        const bool won = claim(*popped, identity);
        if (won) break;
    }
    if (!popped) return;   // nothing is wanted
    const auto state_of = [&opened](Iris::TileIndex tile) noexcept {
        return state_in(std::atomic_ref<std::uint64_t>(opened.states[tile]).load(std::memory_order_acquire));
    };
    const auto at = static_cast<std::uint32_t>(opened.index.rank_of(*popped));
    // The request held to the room left for tiles, so the free tiles a least would pad the wanted tile
    // with never take the room it needs. Another fetch's claim between this read of the head and the
    // claim below can still leave too little; the claim is then refused and the tiles wanted again.
    RequestBytes held = request_size();
    held.most = std::min(held.most, _builder->capacity() - _builder->head());
    held.least = std::min(held.least, held.most);
    const RankSpan plan = plan_fetch(opened.index, opened.remote, ByteRank {at}, held, _in_flight, state_of);
    // The plan's tiles claimed outward from the popped one; the first lost to another fetch ends its side.
    std::uint32_t first = at;
    std::uint32_t end = at + 1;
    while (first > static_cast<std::uint32_t>(plan.first)) {
        const bool won = claim(opened.index.tile_at(ByteRank {first - 1}), identity);
        if (!won) break;
        --first;
    }
    while (end < static_cast<std::uint32_t>(plan.end)) {
        const bool won = claim(opened.index.tile_at(ByteRank {end}), identity);
        if (!won) break;
        ++end;
    }
    // From here the tiles are this request's: a throw before the request is handed out wants them again.
    ByteRange range;
    Iris::File::Offset landing = 0;
    const auto not_handed_out = [this, &range, &popped](const std::string& why) {
        // The bytes kept for tiles: the arena past the tile table's room (create_phantom).
        const Iris::File::Size kept = _arena.capacity() - (claims_from(_file_size) + table_bound(_file_size));
        return "the phantom of " + _source + ": the request of " + std::to_string(range.size) + " bytes around global tile " +
               std::to_string(*popped) + " was not handed out past the " + std::to_string(kept) +
               " bytes kept for tiles, and its tiles stay wanted: " + why;
    };
    try {
        // A Z-stacked layer's tile frame lies just before its stream, so a request starting on one starts there.
        const Iris::TileIndex head_tile = opened.index.tile_at(ByteRank {first});
        const TileEntry& head = opened.remote[head_tile];
        const TileEntry& tail = opened.remote[opened.index.tile_at(ByteRank {end - 1})];
        const Iris::File::Size frame = layer_planes(head_tile) > 1 ? blocks::TILE_PIXEL_DATA::header_size : 0;
        range = {.offset = head.offset - frame, .size = tail.offset + tail.size - (head.offset - frame)};
        landing = _builder->claim(range.size);
    } catch (const std::system_error& e) {   // the arena's commit refused (Windows)
        want_again(first, end);
        throw ResultFailure(codec_failure(SlideError::REMOTE_FETCH_FAILED, not_handed_out(e.what())));
    } catch (const std::runtime_error& e) {
        // IFE's Failure, ARENA_EXHAUSTED: the claim passed the arena's capacity. In this try only the
        // claim throws a std::runtime_error. IFE's claim (at 92d579b) throws its Failure, a
        // std::runtime_error, for a request past the capacity, and std::logic_error once finalized,
        // which the phantom never is; Iris::Memory's commit throws std::system_error, caught above;
        // layer_planes throws std::out_of_range, a std::logic_error. IFE installs no Failure type to
        // catch by name.
        want_again(first, end);
        throw ResultFailure(ife_refusal(Iris::File::FileError::ARENA_EXHAUSTED, not_handed_out(e.what())));
    } catch (const std::exception& e) {
        want_again(first, end);
        throw ResultFailure(codec_failure(SlideError::REMOTE_FETCH_FAILED, not_handed_out(e.what())));
    }
    request = {.source = _source, .range = range, .destination = destination(landing, range.size), .tiles = end - first,
               .complete = FetchCompletion(self, {.kind = Kind::TILES, .range = range, .at = landing,
                                                  .identity = identity, .first = first, .end = end,
                                                  .sent = std::chrono::steady_clock::now()})};
}

void Phantom_t::complete(const detail::Request& request, const Iris::Result& fetched)
{
    if (fetched.succeeded()) time_request(request);
    switch (request.kind) {
        case Kind::HEADER:    return land_opening(fetched, Stage::HEADER_WANTED, &Phantom_t::land_header);
        case Kind::STRUCTURE: return land_opening(fetched, Stage::STRUCTURE_WANTED, &Phantom_t::land_structure);
        case Kind::TILES:     return land_tiles(request, fetched);
    }
}

// RTM Phantom_01
void Phantom_t::land_opening(const Iris::Result& fetched, Stage retry, void (Phantom_t::*land)())
{
    // A failed read is asked for again; bytes the phantom refuses refuse the slide for good.
    if (fetched.failed()) {
        _stage.store(retry, std::memory_order_release);
        throw ResultFailure(fetched);
    }
    try {
        (this->*land)();
    } catch (const ResultFailure& failure) {
        refuse(failure.result());
        throw;
    } catch (const std::exception& e) {
        refuse(refusal(SlideError::REMOTE_VALIDATION_FAILED, e.what()));
        throw ResultFailure(_refusal);
    }
}

// RTM Phantom_01
void Phantom_t::land_header()
{
    // Preconditions: the transport wrote the file's first min(HEADER_AND_SUMMARY, file size) bytes at 0.
    const Iris::File::BYTE* base = _arena.base();
    const Iris::File::Size opening = std::min(HEADER_AND_SUMMARY, _file_size);
    Iris::Result header_check = Iris::File::is_iris_slide_file({.file_ptr = base, .file_size = opening});
    if (header_check.failed()) {   // IFE's own Result, as it came (D12)
        header_check.message = "the remote slide " + _source + ", its first " + std::to_string(opening) + " bytes: " + header_check.message;
        throw ResultFailure(header_check);
    }
    const auto header = Iris::File::versioned_root(base, _file_size);
    if (header.file_size() != _file_size) throw ResultFailure(refusal(SlideError::REMOTE_VALIDATION_FAILED,
        "its header records FILE_SIZE " + std::to_string(header.file_size()) + " bytes, and the store holds " +
        std::to_string(_file_size)));
    // The span of blocks runs from the first block the summary names, or, for a slide written without
    // the summary, the first of the two the header names, to the file's end; land_structure asks for
    // any block named below it.
    const auto summary = header.summary_offset();
    const Iris::File::Offset named = summary.__offset == NULL_OFFSET ? first_in_header(header) : first_in_summary(summary, opening);
    const Iris::File::Offset first = std::max(named, opening);
    if (first == _file_size) throw ResultFailure(refusal(SlideError::REMOTE_VALIDATION_FAILED,
        "it names no block past the first " + std::to_string(opening) + " bytes"));
    _structure = {.offset = first, .size = _file_size - first};
    _cached_from = first;
    _stage.store(Stage::STRUCTURE_WANTED, std::memory_order_release);
}

// RTM Phantom_01
Iris::File::Offset Phantom_t::first_in_summary(const blocks::FILE_SUMMARY& summary, Iris::File::Size opening) const
{
    if (summary.__offset > opening || opening - summary.__offset < summary.extent())
        throw ResultFailure(refusal(SlideError::REMOTE_VALIDATION_FAILED,
            "its file summary, " + std::to_string(summary.extent()) + " bytes at offset " + std::to_string(summary.__offset) +
            ", lies past the first " + std::to_string(opening) + " bytes, where IFE places it"));
    const blocks::Status status = summary.validate();
    if (!status) throw ResultFailure(check_refusal(status, "its file summary"));
    // The blocks the summary names, and those they reach that it does not list (attributes, images,
    // annotations, the clinical stream), every one of which the encoder writes after the tiles
    // (ARCHITECTURE §3 row 20).
    return lowest_named({summary.tile_table_offset().__offset, summary.layer_extents_offset().__offset,
                         summary.tile_offsets_offset().__offset, summary.metadata_offset().__offset,
                         summary.icc_profile_offset().__offset, summary.cipher_run_offset().__offset}, _file_size);
}

// RTM Phantom_01
Iris::File::Offset Phantom_t::first_in_header(const blocks::FILE_HEADER& header) const
{
    // A slide written without IFE's file summary: the header names the tile table and the metadata, and
    // the tile table names the tile offsets, layer extents and cipher below it, one request later.
    const blocks::Status status = header.validate();
    if (!status) throw ResultFailure(check_refusal(status, "its file header"));
    return lowest_named({header.tile_table_offset().__offset, header.metadata_offset().__offset}, _file_size);
}

// RTM Phantom_01, Phantom_03
void Phantom_t::land_structure()
{
    Iris::File::BYTE* base = _arena.base();
    const auto header = Iris::File::versioned_root(base, _file_size);
    // The tile entries IFE's lift walks: the header's tile table's array.
    const auto table = header.tile_table_offset();
    blocks::Status status = table.validate();
    if (!status) throw ResultFailure(check_refusal(status, "its tile table"));
    const auto metadata = header.metadata_offset();
    status = metadata.validate();
    if (!status) throw ResultFailure(check_refusal(status, "its metadata"));
    // A block the tile table or the metadata names below the span cached so far is asked for first, from
    // the lowest of them up to the span: one more request for a slide written without IFE's file summary,
    // whose tile offsets, layer extents and cipher only the tile table above them names.
    const Iris::File::Offset below = std::max(std::min(HEADER_AND_SUMMARY, _file_size), lowest_named({
        table.tile_offsets_offset().__offset, table.layer_extents_offset().__offset, table.cipher_offset().__offset,
        metadata.attributes_offset().__offset, metadata.images_offset().__offset, metadata.icc_color_offset().__offset,
        metadata.annotations_offset().__offset, metadata.clinical_offset().__offset}, _cached_from));
    if (below < _cached_from) {
        _structure = {.offset = below, .size = _cached_from - below};
        _cached_from = below;
        _stage.store(Stage::STRUCTURE_WANTED, std::memory_order_release);
        return;
    }
    const auto offsets = table.tile_offsets_offset();
    status = offsets.validate();
    if (!status) throw ResultFailure(check_refusal(status, "its tile offsets"));
    // Each entry kept as the reference upstream, checked, then set to NULL_TILE in the cache through
    // IFE's field offsets, so IFE's lift passes over the tiles, whose bytes land past the cache.
    const std::uint32_t count = Iris::File::readable_entries(offsets);
    std::vector<TileEntry> remote(count);
    for (std::uint32_t tile = 0; tile < count; ++tile) {
        const auto entry = offsets.entry(tile);
        remote[tile] = {.offset = entry.offset(), .size = entry.size_field()};
        const char* why = entry_error(remote[tile], _file_size, header.extent());
        if (why) throw ResultFailure(ife_refusal(Iris::File::FileError::BAD_TILE_ENTRY,   // IFE's lift's code for it
            "global tile " + std::to_string(tile) + " (OFFSET " + std::to_string(remote[tile].offset) + ", SIZE " +
            std::to_string(remote[tile].size) + ") " + why + " of " + std::to_string(_file_size) + " bytes"));
        Iris::File::store_u40(base + entry.__offset + TILE_ENTRY_OFFSET, NULL_TILE);
    }
    // The phantom's own tile table, at its fixed place past the cache, before the Builder's head: fresh
    // pages, every tile FREE. Only the pages it uses are committed, and the requests' room past its bound
    // is exactly the capacity.
    const Iris::File::Size table_bytes = Iris::File::Size {count} * sizeof(std::uint64_t);
    if (table_bytes > table_bound(_file_size)) throw std::logic_error
        ("the tile offsets array holds " + std::to_string(count) + " entries, past the table bound of a " +
         std::to_string(_file_size) + "-byte file");
    const Iris::File::Offset table_at = claims_from(_file_size);
    _arena.commit(table_at, table_bytes);
    const std::span<std::uint64_t> states(reinterpret_cast<std::uint64_t*>(base + table_at), count);
    // The Parser borrows the arena's first file-size bytes; the Slide lifts them now, refusing with
    // IFE's Result a structure IFE refuses (D12).
    _opened.emplace(std::move(remote), request_size().most, states, _context,
                    Iris::File::Parser(Iris::File::FileAccessInfo {.file_ptr = base, .file_size = _file_size}), this);
    _stage.store(Stage::OPEN, std::memory_order_release);
}

// RTM Phantom_05, Phantom_07
void Phantom_t::land_tiles(const detail::Request& request, const Iris::Result& fetched)
{
    Opened& opened = *_opened;
    Iris::Result outcome = fetched;   // the read's failure, or else the first tile refused
    for (std::uint32_t rank = request.first; rank < request.end; ++rank) {
        const Iris::TileIndex tile = opened.index.tile_at(ByteRank {rank});
        const std::uint64_t landed = fetched.succeeded() ? landed_word(request, tile, outcome) : word_of(TileState::WANTED);
        // A request's tiles are its own while GETTING: no other thread writes their words, so a store
        // publishes the landed bytes to every reader's acquire load.
        std::atomic_ref<std::uint64_t>(opened.states[tile]).store(landed, std::memory_order_release);
        if (state_in(landed) == TileState::WANTED) _wanted.push(tile);
    }
    if (outcome.failed()) throw ResultFailure(outcome);
}

// RTM Phantom_05
std::uint64_t Phantom_t::landed_word(const detail::Request& request, Iris::TileIndex tile, Iris::Result& outcome) const
{
    const TileEntry& entry = _opened->remote[tile];
    const Iris::File::Offset at = request.at + (entry.offset - request.range.offset);
    const std::uint16_t planes = layer_planes(tile);
    if (planes <= 1) return resident(1, at);
    // A Z-stacked tile is one AV1 stream whose frames are its focal planes, as a video codec codes
    // them; IFE's tile frame just before the stream records its tile index and plane count. It is
    // checked with IFE's own check over the arena shifted so the stream sits at its file offset, which
    // the frame's VALIDATION records; the shift is positive, since every landing lies past the cache.
    const Iris::File::Offset shift = at - entry.offset;
    const Iris::File::BYTE* shifted = _arena.base() + shift;
    const Iris::File::Size size = _arena.capacity() - shift;
    const std::uint32_t version = Iris::File::versioned_root(_arena.base(), _file_size).__version;
    const char* why = Iris::File::tile_frame_error(shifted, size, version, entry.offset, tile, planes);
    if (!why) return resident(blocks::TILE_PIXEL_DATA {shifted, entry.offset, size, version}.z_planes().value_or(0), at);
    if (outcome.succeeded()) outcome = ife_refusal(Iris::File::FileError::BAD_TILE_ENTRY,   // IFE's lift's code for it
        "global tile " + std::to_string(tile) + " (OFFSET " + std::to_string(entry.offset) + ", SIZE " +
        std::to_string(entry.size) + ") " + why + " in the bytes landed for [" + std::to_string(request.range.offset) +
        ", " + std::to_string(request.range.offset + request.range.size) + "); its request is asked for again");
    return word_of(TileState::WANTED);
}

void Phantom_t::refuse(const Iris::Result& refused)
{
    _refusal = refused;
    _stage.store(Stage::REFUSED, std::memory_order_release);
}

Iris::Result Phantom_t::refusal(SlideError code, const std::string& why) const
{
    return codec_failure(code, "the remote slide " + _source + " was refused: " + why);
}

// RTM Phantom_01, Phantom_05
Iris::Result Phantom_t::ife_refusal(Iris::File::FileError code, const std::string& why) const
{
    // A failure IFE's checks found keeps IFE's domain and code (D12), as a local slide's open returns it.
    return Iris::Result::failure(Iris::Domain::IRIS_FILE_EXTENSION, code, "the remote slide " + _source + " was refused: " + why);
}

Iris::Result Phantom_t::check_refusal(const blocks::Status& status, const std::string& block) const
{
    return ife_refusal(file_error_of(status.code), block + " fails IFE's check: " + status_text(status));
}

void Phantom_t::want_again(std::uint32_t first, std::uint32_t end)
{
    for (std::uint32_t rank = first; rank < end; ++rank) {
        const Iris::TileIndex tile = _opened->index.tile_at(ByteRank {rank});
        std::atomic_ref<std::uint64_t>(_opened->states[tile]).store(word_of(TileState::WANTED), std::memory_order_release);
        _wanted.push(tile);
    }
}

// RTM Phantom_03, Phantom_07
bool Phantom_t::claim(Iris::TileIndex tile, std::uint64_t identity) noexcept
{
    std::atomic_ref<std::uint64_t> word(_opened->states[tile]);
    std::uint64_t seen = word.load(std::memory_order_acquire);
    // A lost compare-and-swap reloads `seen`: a reader may have made the tile WANTED meanwhile, which
    // this fetch may still claim; any other state belongs to another fetch.
    while (state_in(seen) == TileState::FREE || state_in(seen) == TileState::WANTED)
        if (word.compare_exchange_weak(seen, getting(identity), std::memory_order_acq_rel, std::memory_order_acquire)) return true;
    return false;
}

std::uint16_t Phantom_t::layer_planes(Iris::TileIndex tile) const
{
    // IFE's global tile indexing numbers every tile of a layer before the next layer's.
    const auto& table = _opened->slide.abstraction().tileTable;
    std::uint64_t end = 0;
    for (std::size_t layer = 0; layer < table.extent.layers.size(); ++layer) {
        end += std::uint64_t {table.extent.layers[layer].xTiles} * table.extent.layers[layer].yTiles;
        if (tile < end) return table.planes[layer];
    }
    throw std::out_of_range("global tile " + std::to_string(tile) + " is past the slide's " + std::to_string(end) + " tiles");
}

std::span<std::byte> Phantom_t::destination(Iris::File::Offset at, Iris::File::Size size) const noexcept
{
    return {reinterpret_cast<std::byte*>(_arena.base()) + at, static_cast<std::size_t>(size)};
}

// RTM Phantom_04
/// The bytes a request for tiles may span: PhantomDesc's request size, or one sized from the link
/// (LINK_REQUEST_FLOOR). Until both measures hold a landed request's, the request size is the floor's,
/// LINK_REQUEST_FLOOR to LINK_REQUEST_SPREAD times it: before any request has landed, and when a relaxed
/// read sees one measure noted and not yet the other.
RequestBytes Phantom_t::request_size() const noexcept
{
    if (_request_size) return *_request_size;
    const std::uint64_t quickest = _quickest.load(std::memory_order_relaxed);
    const std::uint64_t rate = _rate.load(std::memory_order_relaxed);
    if (rate == 0 || quickest == std::numeric_limits<std::uint64_t>::max())
        return {.least = LINK_REQUEST_FLOOR, .most = LINK_REQUEST_FLOOR * LINK_REQUEST_SPREAD};
    const std::chrono::duration<double, std::nano> took {static_cast<double>(quickest)};
    const double moved = REQUEST_IN_QUICKEST_TIMES * static_cast<double>(rate) * std::chrono::duration<double>(took).count();
    const auto least = static_cast<Iris::File::Size>(
        std::clamp(moved, static_cast<double>(LINK_REQUEST_FLOOR), static_cast<double>(LINK_REQUEST_CEILING)));
    return {.least = least, .most = least * LINK_REQUEST_SPREAD};
}

// RTM Phantom_04
/// Notes what landed @p request measured of the link: the time from its hand-out to its completion,
/// and the bytes per second it moved. A failed exchange reloads the value it lost to, and the loop
/// ends once that value is as good, so nothing waits on another thread.
void Phantom_t::time_request(const detail::Request& request) noexcept
{
    const auto took = static_cast<std::uint64_t>(std::max<std::chrono::nanoseconds::rep>(
        1, std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - request.sent).count()));
    std::uint64_t quickest = _quickest.load(std::memory_order_relaxed);
    while (took < quickest) {
        const bool stored = _quickest.compare_exchange_weak(quickest, took, std::memory_order_relaxed);
        if (stored) break;
    }
    const double per_second = static_cast<double>(request.range.size) * static_cast<double>(std::nano::den) / static_cast<double>(took);
    const auto rate = static_cast<std::uint64_t>(std::min(per_second, FASTEST_RATE));
    std::uint64_t most = _rate.load(std::memory_order_relaxed);
    while (rate > most) {
        const bool stored = _rate.compare_exchange_weak(most, rate, std::memory_order_relaxed);
        if (stored) break;
    }
}

// RTM Phantom_06
Slide Phantom_t::slide(const Phantom& self)
{
    switch (_stage.load(std::memory_order_acquire)) {
        case Stage::HEADER_WANTED:
        case Stage::HEADER_GETTING:
        case Stage::STRUCTURE_WANTED:
        case Stage::STRUCTURE_GETTING:
            return nullptr;   // not open yet, a value get_phantom_slide documents
        case Stage::OPEN:
            return Slide(self, &_opened->slide);   // shares the phantom's ownership
        case Stage::REFUSED:
            throw ResultFailure(_refusal);
    }
    throw std::logic_error("the phantom's opening stage is not one this build knows");
}

// RTM Phantom_06, Phantom_07
PhantomTile Phantom_t::tile(std::uint64_t global)
{
    // Preconditions: the slide is open, since its Slide exists, and Slide_t's read has bounded
    // @p global through the parser.
    Opened& opened = *_opened;
    const TileEntry& entry = opened.remote[global];
    if (entry.offset == NULL_TILE) return {.resident = true};   // not encoded: nothing to fetch
    const auto tile = static_cast<Iris::TileIndex>(global);
    std::atomic_ref<std::uint64_t> word(opened.states[tile]);
    std::uint64_t seen = word.load(std::memory_order_acquire);
    if (state_in(seen) == TileState::RESIDENT)
        return {.stream = {_arena.base() + offset_in(seen), entry.size}, .planes = planes_in(seen), .resident = true};
    // A free tile is wanted from now on, and queued once, by the reader whose compare-and-swap wins.
    if (state_in(seen) != TileState::FREE || !word.compare_exchange_strong(seen, word_of(TileState::WANTED), std::memory_order_acq_rel))
        return {};
    try {
        _wanted.push(tile);
    } catch (const std::bad_alloc&) {
        // Back to FREE, so a later read queues it, unless a request claimed it meanwhile.
        std::uint64_t wanted = word_of(TileState::WANTED);
        static_cast<void>(word.compare_exchange_strong(wanted, word_of(TileState::FREE), std::memory_order_acq_rel));
        throw;
    }
    return {};
}

// ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~ //
// MARK: - The boundary
// ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~ //

// RTM Phantom_01
Iris::Result create_phantom(const PhantomDesc& desc, Phantom& phantom) noexcept
{
    const auto not_made = [&desc](SlideError code, const std::string& why) {
        return codec_failure(code, "the phantom of " + desc.source + " was not made: " + why);
    };
    try {
        if (desc.file_size < SHORTEST_HEADER) return not_made(SlideError::REMOTE_NOT_IRIS_FILE,
            "the remote file holds " + std::to_string(desc.file_size) + " bytes, fewer than the " +
            std::to_string(SHORTEST_HEADER) + " of an Iris file header");
        if (desc.request_size && (desc.request_size->most == 0 || desc.request_size->least > desc.request_size->most)) return not_made(SlideError::REMOTE_FETCH_FAILED,
            "a request size of at least " + std::to_string(desc.request_size->least) + " and at most " + std::to_string(desc.request_size->most) +
            " bytes: its most must be above 0 and no less than its least");
        const Iris::File::Size tiles = desc.capacity ? desc.capacity : desc.file_size;
        // Each term is below the limit before they are added, so the sum cannot wrap.
        const bool addressable = desc.file_size < ARENA_LIMIT && tiles < ARENA_LIMIT &&
                                 claims_from(desc.file_size) + table_bound(desc.file_size) + tiles < ARENA_LIMIT;
        const Iris::File::Size arena = addressable ? claims_from(desc.file_size) + table_bound(desc.file_size) + tiles : 0;
        if (!addressable || arena > std::numeric_limits<std::size_t>::max()) return not_made(SlideError::REMOTE_FETCH_FAILED,
            "a file of " + std::to_string(desc.file_size) + " bytes with " + std::to_string(tiles) +
            " bytes for tiles needs an arena past the " + std::to_string(std::min<std::uint64_t>(ARENA_LIMIT, std::numeric_limits<std::size_t>::max())) +
            " bytes this build addresses");
        phantom = std::make_shared<Phantom_t>(desc, arena);
        return Iris::Result::success();
    } catch (const std::exception& e) {
        return not_made(SlideError::REMOTE_FETCH_FAILED, e.what());
    } catch (...) {
        return not_made(SlideError::REMOTE_FETCH_FAILED, "an exception of an unknown type");
    }
}

// RTM Phantom_04
Iris::Result detail::next_fetch(const Phantom& phantom, FetchRequest& request) noexcept
{
    try {
        if (!phantom) return codec_failure(SlideError::REMOTE_FETCH_FAILED, "no phantom was given to fetch for");
        phantom->next(phantom, request);
        return Iris::Result::success();
    } catch (const ResultFailure& failure) {
        return failure.result();
    } catch (const std::exception& e) {
        return codec_failure(SlideError::REMOTE_FETCH_FAILED, std::string("the phantom's next request was not made: ") + e.what());
    } catch (...) {
        return codec_failure(SlideError::REMOTE_FETCH_FAILED, "the phantom's next request was not made: an exception of an unknown type");
    }
}

// RTM Phantom_06
Iris::Result get_phantom_slide(const Phantom& phantom, Slide& slide) noexcept
{
    try {
        if (!phantom) return codec_failure(SlideError::REMOTE_FETCH_FAILED, "no phantom was given for its slide");
        slide = phantom->slide(phantom);
        return Iris::Result::success();
    } catch (const ResultFailure& failure) {
        return failure.result();
    } catch (const std::exception& e) {
        return codec_failure(SlideError::REMOTE_FETCH_FAILED, std::string("the phantom's slide was not given: ") + e.what());
    } catch (...) {
        return codec_failure(SlideError::REMOTE_FETCH_FAILED, "the phantom's slide was not given: an exception of an unknown type");
    }
}

// RTM Phantom_06
Iris::Result get_slide_phantom(const Slide& slide, Phantom& phantom) noexcept
{
    if (!slide) return codec_failure(SlideError::REMOTE_FETCH_FAILED, "no slide was given for its phantom");
    // The slide's ownership is the phantom's (Phantom_t::slide), so the phantom shares it.
    phantom = slide->phantom() ? Phantom(slide, slide->phantom()) : nullptr;
    return Iris::Result::success();
}

// RTM Phantom_05
namespace {
Iris::Result dropped()
{
    return codec_failure(SlideError::REMOTE_FETCH_FAILED, "the request was dropped before its transport completed it");
}
} // namespace

FetchCompletion& FetchCompletion::operator=(FetchCompletion&& other) noexcept
{
    if (this == &other) return *this;
    // The request this completion held is dropped: it completes as failed, so it is asked for again.
    if (_phantom) static_cast<void>((*this)(dropped()));
    _phantom = std::move(other._phantom);
    _request = other._request;
    return *this;
}

FetchCompletion::~FetchCompletion()
{
    if (_phantom) static_cast<void>((*this)(dropped()));
}

Iris::Result FetchCompletion::operator()(const Iris::Result& fetched) noexcept
{
    // Moved out first, which leaves _phantom empty, so a second call finds the completion empty.
    const Phantom phantom = std::move(_phantom);
    if (!phantom) return codec_failure(SlideError::REMOTE_FETCH_FAILED, "this request was already completed: a completion is called once");
    try {
        phantom->complete(_request, fetched);
        return Iris::Result::success();
    } catch (const ResultFailure& failure) {
        return failure.result();
    } catch (const std::exception& e) {
        return codec_failure(SlideError::REMOTE_FETCH_FAILED, std::string("the request was not landed: ") + e.what());
    } catch (...) {
        return codec_failure(SlideError::REMOTE_FETCH_FAILED, "the request was not landed: an exception of an unknown type");
    }
}
} // namespace IrisSlide
