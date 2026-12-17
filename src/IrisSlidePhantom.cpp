// Copyright (c) 2026 Aptix Bio
//
//
//  IrisSlidePhantom.cpp
//  Iris
//
//  A remote slide's phantom (ARCHITECTURE D13, PhantomSlide_20): the requests it hands the caller's
//  network function and what each completion lands. The layout comes from IFE alone (D1, amended by D13):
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
/// The focal planes of a tile on a layer that is not Z-stacked.
constexpr std::uint16_t SINGLE_PLANE = 1;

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
/// low two bits; while WANTED, the view it is wanted in is above them (want_tiles); while GETTING, the
/// claiming request's identity is above them; once RESIDENT, the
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
// RTM Phantom_10
constexpr std::uint64_t wanted_in(std::uint64_t view) noexcept
{
    return word_of(TileState::WANTED) | view << STATE_BITS;
}
// RTM Phantom_10
constexpr std::uint64_t view_in(std::uint64_t word) noexcept { return word >> STATE_BITS; }
/// Whether @p word is a tile wanted only in a view before @p view, which a fetch lets go.
constexpr bool is_stale(std::uint64_t word, std::uint64_t view) noexcept
{
    return state_in(word) == TileState::WANTED && view_in(word) < view;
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

RemoteSlide_t::RemoteSlide_t(const RemoteSlideDesc& desc) :
_context    (desc.context ? desc.context : std::make_shared<Context_t>(ContextCreateInfo {})),
_source     (desc.source),
_capacity   (desc.capacity),
_keep_retrieved_tile_indices (desc.keep_retrieved_tile_indices),
_request_size     (desc.request_size),
_opening    (HEADER_AND_SUMMARY)
{
}

RemoteSlide_t::Opened::Opened(std::vector<TileEntry>&& remote_tiles, Iris::File::Size request_most, std::span<std::uint64_t> state_words,
                          const Context& context, const Iris::File::Parser& parser, RemoteSlide_t* phantom) :
remote  (std::move(remote_tiles)),
index   (remote, request_most),
states  (state_words),
slide   (context, parser, phantom)
{
}

// RTM Phantom_04
void RemoteSlide_t::next(const RemoteSlide& self, FetchRequest& request)
{
    const Stage stage = _stage.load(std::memory_order_acquire);
    switch (stage) {
        case Stage::HEADER_WANTED:
            return request_opening(self, stage, Stage::HEADER_GETTING, Kind::HEADER,
                                   {.offset = 0, .size = HEADER_AND_SUMMARY}, request);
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

void RemoteSlide_t::request_opening(const RemoteSlide& self, Stage wanted, Stage getting, Kind kind, ByteRange range,
                                FetchRequest& request)
{
    // Lost to another thread's fetch_tiles, which asks for it instead.
    if (!_stage.compare_exchange_strong(wanted, getting, std::memory_order_acq_rel)) return;
    // The header's bytes go to their own buffer: the arena is sized from the FILE_SIZE they carry.
    const std::span<std::byte> into = kind == Kind::HEADER ? std::span<std::byte>(_opening) : destination(range.offset, range.size);
    request = {.source = _source, .range = range, .destination = into,
               .complete = FetchCompletion(self, {.kind = kind, .range = range, .at = range.offset,
                                                  .sent = std::chrono::steady_clock::now()})};
}

// RTM Phantom_04, Phantom_10
void RemoteSlide_t::request_tiles(const RemoteSlide& self, FetchRequest& request)
{
    const bool retried = request_retry(self, request);   // a failed request's tiles first: older reads wait on them
    if (retried) return;
    Opened& opened = *_opened;
    // The oldest wanted tile this fetch claims; one landed or claimed by another fetch since it was
    // queued is passed over, and one no longer wanted is let go (want_tiles).
    Iris::FIFO::Queue<Iris::TileIndex>::Consumer wanted(_wanted);
    std::optional<Iris::TileIndex> popped = wanted.pop();
    std::uint64_t identity = 0;
    for (; popped; popped = wanted.pop()) {
        const bool released = let_go(*popped);
        if (released) continue;
        identity = _fetches.fetch_add(1, std::memory_order_relaxed) + 1;
        const bool won = claim(*popped, identity, Claim::WANTED);
        if (won) break;
    }
    if (!popped) return;   // nothing is wanted
    // A tile wanted only in an earlier view is planned as free: no read waits on it.
    const std::uint64_t view = _view.load(std::memory_order_acquire);
    const auto state_of = [&opened, view](Iris::TileIndex tile) noexcept {
        const std::uint64_t word = std::atomic_ref<std::uint64_t>(opened.states[tile]).load(std::memory_order_acquire);
        return is_stale(word, view) ? TileState::FREE : state_in(word);
    };
    const auto at = static_cast<std::uint32_t>(opened.index.rank_of(*popped));
    // The request held to the room left for tiles, so the free tiles a least would pad the wanted tile
    // with never take the room it needs. Another fetch's claim between this read of the head and the
    // claim below can still leave too little; the claim is then refused and the tiles wanted again.
    RequestBytes held = request_size();
    held.most = std::min(held.most, _builder->capacity() - _builder->head());
    held.least = std::min(held.least, held.most);
    const RankSpan plan = plan_fetch(opened.index, opened.remote, ByteRank {at}, held, state_of);
    // The plan's tiles claimed outward from the popped one; the first lost to another fetch ends its side.
    std::uint32_t first = at;
    std::uint32_t end = at + 1;
    while (first > static_cast<std::uint32_t>(plan.first)) {
        const bool won = claim(opened.index.tile_at(ByteRank {first - 1}), identity, Claim::WANTED_OR_FREE);
        if (!won) break;
        --first;
    }
    while (end < static_cast<std::uint32_t>(plan.end)) {
        const bool won = claim(opened.index.tile_at(ByteRank {end}), identity, Claim::WANTED_OR_FREE);
        if (!won) break;
        ++end;
    }
    // From here the tiles are this request's: a throw before the request is handed out wants them again.
    ByteRange range;
    Iris::File::Offset landing = 0;
    const auto not_handed_out = [this, &range, &popped](const std::string& why) {
        // The bytes kept for tiles: the arena past the tile table's room (detail::create_remote_slide).
        const Iris::File::Size kept = _arena.capacity() - (claims_from(_file_size) + table_bound(_file_size));
        return "the remote slide " + shown_source(_source) + ": the request of " + std::to_string(range.size) + " bytes around global tile " +
               std::to_string(*popped) + " was not handed out past the " + std::to_string(kept) +
               " bytes kept for tiles, and its tiles stay wanted: " + why;
    };
    try {
        range = span_of(first, end);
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
    hand_out(self, {.kind = Kind::TILES, .range = range, .at = landing, .identity = identity, .first = first, .end = end,
                    .sent = std::chrono::steady_clock::now(), .next = first}, request);
}

// RTM Phantom_05, Phantom_09
/// The oldest failed request's tiles not landed, handed out into the arena bytes their request reserved.
/// Whether there was one.
bool RemoteSlide_t::request_retry(const RemoteSlide& self, FetchRequest& request)
{
    Iris::FIFO::Queue<detail::Request>::Consumer retries(_retries);
    std::optional<detail::Request> again = retries.pop();
    if (!again) return false;
    again->sent = std::chrono::steady_clock::now();
    hand_out(self, *again, request);
    return true;
}

/// @p record handed to the network function as @p request: its range, the arena bytes it lands in, and its completion.
void RemoteSlide_t::hand_out(const RemoteSlide& self, const detail::Request& record, FetchRequest& request)
{
    request = {.source = _source, .range = record.range, .destination = destination(record.at, record.range.size),
               .tiles = record.end - record.first, .complete = FetchCompletion(self, record)};
}

// RTM Phantom_05, Phantom_09
/// Queues the tiles [@p first, @p end) of @p request, which did not land, to be asked for again into the
/// arena bytes @p request reserved for them (decided 2026-12-08: a retry needs no new room). They stay
/// GETTING under its identity meanwhile, so no other fetch claims them.
void RemoteSlide_t::retry(const detail::Request& request, std::uint32_t first, std::uint32_t end)
{
    if (first == end) return;
    const ByteRange range = span_of(first, end);
    _retries.push(detail::Request {.kind = Kind::TILES, .range = range, .at = request.at + (range.offset - request.range.offset),
                                   .identity = request.identity, .first = first, .end = end, .next = first});
}

/// The file bytes of the tiles at ranks [@p first, @p end): a Z-stacked layer's tile frame lies just
/// before its stream, so a span starting on one starts there.
ByteRange RemoteSlide_t::span_of(std::uint32_t first, std::uint32_t end) const
{
    const Iris::TileIndex head_tile = _opened->index.tile_at(ByteRank {first});
    const TileEntry& head = _opened->remote[head_tile];
    const TileEntry& tail = _opened->remote[_opened->index.tile_at(ByteRank {end - 1})];
    const Iris::File::Size frame = layer_planes(head_tile) > 1 ? blocks::TILE_PIXEL_DATA::header_size : 0;
    return {.offset = head.offset - frame, .size = tail.offset + tail.size - (head.offset - frame)};
}

void RemoteSlide_t::complete(const detail::Request& request, const Iris::Result& fetched)
{
    if (fetched.succeeded()) time_request(request);
    switch (request.kind) {
        case Kind::HEADER:    return land_opening(fetched, Stage::HEADER_WANTED, &RemoteSlide_t::land_header);
        case Kind::STRUCTURE: return land_opening(fetched, Stage::STRUCTURE_WANTED, &RemoteSlide_t::land_structure);
        case Kind::TILES:     return land_tiles(request, fetched);
    }
}

// RTM Phantom_01
void RemoteSlide_t::land_opening(const Iris::Result& fetched, Stage retry, void (RemoteSlide_t::*land)())
{
    // A failed read fails the open; bytes the cache refuses refuse the slide for good. Either way the
    // stage leaves GETTING, so an opener waiting on it in await_opening wakes; an exception of another
    // type is refused at the boundary (FetchCompletion::operator(), abandon_opening).
    if (fetched.failed()) {
        settle(_opening_failure, fetched, retry);
        throw ResultFailure(fetched);
    }
    try {
        (this->*land)();
    } catch (const ResultFailure& failure) {
        refuse(failure.result());
        throw;
    } catch (const std::exception& e) {
        refuse(refusal_or_lost(e.what()));
        throw ResultFailure(_refusal);
    }
}

// RTM Phantom_01, Phantom_07
Iris::Result RemoteSlide_t::refusal_or_lost(const char* why) const noexcept
{
    try {
        return refusal(SlideError::REMOTE_VALIDATION_FAILED, why);
    } catch (const std::exception&) {
        return lost_refusal();   // the refusal's own text could not be made
    }
}

// RTM Phantom_01, Phantom_07
Iris::Result RemoteSlide_t::lost_refusal() noexcept
{
    // No allocation: only out of memory reaches here, so the refusal carries its code without a message.
    Iris::Result lost;
    lost.domain = Iris::Domain::IRIS_SLIDE;
    lost.code = static_cast<std::uint32_t>(SlideError::REMOTE_VALIDATION_FAILED);
    return lost;
}

// RTM Phantom_01, Phantom_07
void RemoteSlide_t::settle(Iris::Result& into, const Iris::Result& result, Stage stage) noexcept
{
    const bool copied = copy_result(into, result);
    if (!copied) into = lost_refusal();   // its message could not be copied
    publish(stage);
}

// RTM Phantom_01, Phantom_07
bool RemoteSlide_t::copy_result(Iris::Result& into, const Iris::Result& result) noexcept
{
    try {
        into = result;
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

// RTM Phantom_01, Phantom_07
void RemoteSlide_t::abandon_opening(const detail::Request& request) noexcept
{
    if (request.kind == Kind::TILES) return;   // a request for tiles holds no opener
    refuse(refusal_or_lost("an exception of an unknown type"));
}
// RTM Phantom_01
void RemoteSlide_t::land_header()
{
    // Preconditions: the network function wrote the file's first HEADER_AND_SUMMARY bytes into _opening.
    const Iris::File::Size opening = HEADER_AND_SUMMARY;
    const auto* read = reinterpret_cast<const Iris::File::BYTE*>(_opening.data());
    Iris::Result header_check = Iris::File::is_iris_slide_file({.file_ptr = read, .file_size = opening});
    if (header_check.failed()) {   // IFE's own Result, as it came (D12)
        header_check.message = "the remote slide " + shown_source(_source) + ", its first " + std::to_string(opening) + " bytes: " + header_check.message;
        throw ResultFailure(header_check);
    }
    // The file's size comes from its own header, so the caller asks the store for nothing before the open.
    reserve_cache(Iris::File::versioned_root(read, opening).file_size());
    const Iris::File::BYTE* base = _arena.base();
    const auto header = Iris::File::versioned_root(base, _file_size);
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
    publish(Stage::STRUCTURE_WANTED);
}

// RTM Phantom_01
void RemoteSlide_t::reserve_cache(Iris::File::Size file_size)
{
    if (file_size < HEADER_AND_SUMMARY) throw ResultFailure(refusal(SlideError::REMOTE_NOT_IRIS_FILE,
        "its header records FILE_SIZE " + std::to_string(file_size) + " bytes, fewer than the " +
        std::to_string(HEADER_AND_SUMMARY) + " of an Iris file header and summary"));
    const Iris::File::Size tiles = _capacity ? _capacity : file_size;
    // Each term is below the limit before they are added, so the sum cannot wrap.
    const bool addressable = file_size < ARENA_LIMIT && tiles < ARENA_LIMIT &&
                             claims_from(file_size) + table_bound(file_size) + tiles < ARENA_LIMIT;
    const Iris::File::Size bytes = addressable ? claims_from(file_size) + table_bound(file_size) + tiles : 0;
    if (!addressable || bytes > std::numeric_limits<std::size_t>::max()) throw ResultFailure(refusal(SlideError::REMOTE_FETCH_FAILED,
        "a file of " + std::to_string(file_size) + " bytes with " + std::to_string(tiles) + " bytes for tiles needs a cache past the " +
        std::to_string(std::min<std::uint64_t>(ARENA_LIMIT, std::numeric_limits<std::size_t>::max())) + " bytes this build addresses"));
    _arena = reserve_arena(bytes);
    // The whole file's range committed now, so every byte of it reads, as zeros where nothing was fetched:
    // a Windows anonymous arena faults on a page never committed (IrisMemory.hpp), and a hostile offset may
    // point into the gap the requests leave. A no-op on POSIX; the Builder commits its claims.
    _arena.commit(0, file_size);
    std::copy(_opening.begin(), _opening.end(), reinterpret_cast<std::byte*>(_arena.base()));
    _builder = Iris::File::Builder::create({.memory = &_arena, .head = claims_from(file_size) + table_bound(file_size)});
    _file_size = file_size;
}

// RTM Phantom_01
Iris::File::Offset RemoteSlide_t::first_in_summary(const blocks::FILE_SUMMARY& summary, Iris::File::Size opening) const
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
Iris::File::Offset RemoteSlide_t::first_in_header(const blocks::FILE_HEADER& header) const
{
    // A slide written without IFE's file summary: the header names the tile table and the metadata, and
    // the tile table names the tile offsets, layer extents and cipher below it, one request later.
    const blocks::Status status = header.validate();
    if (!status) throw ResultFailure(check_refusal(status, "its file header"));
    return lowest_named({header.tile_table_offset().__offset, header.metadata_offset().__offset}, _file_size);
}

// RTM Phantom_01, Phantom_03
void RemoteSlide_t::land_structure()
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
    const Iris::File::Offset below = std::max(HEADER_AND_SUMMARY, lowest_named({
        table.tile_offsets_offset().__offset, table.layer_extents_offset().__offset, table.cipher_offset().__offset,
        metadata.attributes_offset().__offset, metadata.images_offset().__offset, metadata.icc_color_offset().__offset,
        metadata.annotations_offset().__offset, metadata.clinical_offset().__offset}, _cached_from));
    if (below < _cached_from) {
        _structure = {.offset = below, .size = _cached_from - below};
        _cached_from = below;
        publish(Stage::STRUCTURE_WANTED);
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
    publish(Stage::OPEN);
}

// RTM Phantom_05, Phantom_07, Phantom_09
void RemoteSlide_t::land_tiles(const detail::Request& request, const Iris::Result& fetched)
{
    // The tiles from request.next on: those before it landed as they were received.
    if (fetched.failed()) {
        retry(request, request.next, request.end);
        throw ResultFailure(fetched);
    }
    Iris::Result outcome = Iris::Result::success();   // the first tile refused
    for (std::uint32_t rank = request.next; rank < request.end; ++rank) {
        const bool landed = land_tile(request, rank, outcome);
        if (!landed) retry(request, rank, rank + 1);
    }
    if (outcome.failed()) throw ResultFailure(outcome);
}

// RTM Phantom_09
void RemoteSlide_t::receive(detail::Request& request, Iris::File::Size received)
{
    if (received < request.received || received > request.range.size) throw ResultFailure(codec_failure(SlideError::REMOTE_FETCH_FAILED,
        "the request for " + std::to_string(request.range.size) + " bytes of " + shown_source(_source) + " from byte " +
        std::to_string(request.range.offset) + " was told " + std::to_string(received) + " bytes were received after " +
        std::to_string(request.received) + ": the count only rises, and to the request's size at most"));
    request.received = received;
    if (request.kind != Kind::TILES) return;   // the opening's requests land whole, in their completions
    Iris::Result outcome = Iris::Result::success();   // the first tile refused
    for (; request.next < request.end && is_received(request, request.next); ++request.next) {
        const bool landed = land_tile(request, request.next, outcome);
        if (!landed) retry(request, request.next, request.next + 1);
    }
    if (outcome.failed()) throw ResultFailure(outcome);
}

// RTM Phantom_05, Phantom_09
/// Lands the tile at @p rank of @p request, its bytes written: a Z-stacked tile's frame checked, then
/// RESIDENT by one release store, and kept for drain_on_received_callbacks. A refused frame leaves the tile as
/// it was and sets @p outcome. Whether it landed.
bool RemoteSlide_t::land_tile(const detail::Request& request, std::uint32_t rank, Iris::Result& outcome)
{
    const Iris::TileIndex tile = _opened->index.tile_at(ByteRank {rank});
    const std::uint64_t landed = landed_word(request, tile, outcome);
    if (state_in(landed) != TileState::RESIDENT) return false;
    // A request's tiles are its own while GETTING: no other thread writes their words, so a store
    // publishes the landed bytes to every reader's acquire load.
    std::atomic_ref<std::uint64_t>(_opened->states[tile]).store(landed, std::memory_order_release);
    if (_keep_retrieved_tile_indices) _received.push(place_of(tile));
    return true;
}

/// Whether every byte of the tile at @p rank of @p request lies within the bytes received.
bool RemoteSlide_t::is_received(const detail::Request& request, std::uint32_t rank) const
{
    const TileEntry& entry = _opened->remote[_opened->index.tile_at(ByteRank {rank})];
    return entry.offset + entry.size - request.range.offset <= request.received;
}

// RTM Phantom_09
void RemoteSlide_t::take_received(std::vector<RemoteTile>& tiles)
{
    Iris::FIFO::Queue<RemoteTile>::Consumer received(_received);
    for (std::optional<RemoteTile> landed = received.pop(); landed; landed = received.pop()) tiles.push_back(*landed);
}

// RTM Phantom_05
std::uint64_t RemoteSlide_t::landed_word(const detail::Request& request, Iris::TileIndex tile, Iris::Result& outcome) const
{
    const TileEntry& entry = _opened->remote[tile];
    const Iris::File::Offset at = request.at + (entry.offset - request.range.offset);
    const std::uint16_t planes = layer_planes(tile);
    if (planes <= SINGLE_PLANE) return resident(SINGLE_PLANE, at);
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

void RemoteSlide_t::refuse(const Iris::Result& refused) noexcept
{
    settle(_refusal, refused, Stage::REFUSED);
}

// RTM Phantom_07
void RemoteSlide_t::publish(Stage stage) noexcept
{
    _stage.store(stage, std::memory_order_release);
    _stage.notify_all();
}

Iris::Result RemoteSlide_t::refusal(SlideError code, const std::string& why) const
{
    return codec_failure(code, "the remote slide " + shown_source(_source) + " was refused: " + why);
}

// RTM Phantom_01, Phantom_05
Iris::Result RemoteSlide_t::ife_refusal(Iris::File::FileError code, const std::string& why) const
{
    // A failure IFE's checks found keeps IFE's domain and code (D12), as a local slide's open returns it.
    return Iris::Result::failure(Iris::Domain::IRIS_FILE_EXTENSION, code, "the remote slide " + shown_source(_source) + " was refused: " + why);
}

Iris::Result RemoteSlide_t::check_refusal(const blocks::Status& status, const std::string& block) const
{
    return ife_refusal(file_error_of(status.code), block + " fails IFE's check: " + status_text(status));
}

// RTM Phantom_04, Phantom_10
void RemoteSlide_t::want_again(std::uint32_t first, std::uint32_t end)
{
    // Wanted in the latest view: the reads that wanted them still wait on them.
    const std::uint64_t now = wanted_in(_view.load(std::memory_order_acquire));
    for (std::uint32_t rank = first; rank < end; ++rank) {
        const Iris::TileIndex tile = _opened->index.tile_at(ByteRank {rank});
        std::atomic_ref<std::uint64_t>(_opened->states[tile]).store(now, std::memory_order_release);
        _wanted.push(tile);
    }
}

// RTM Phantom_06, Phantom_10
void RemoteSlide_t::want_tile(Iris::TileIndex tile, std::uint64_t view)
{
    std::atomic_ref<std::uint64_t> word(_opened->states[tile]);
    std::uint64_t seen = word.load(std::memory_order_acquire);
    // A lost compare-and-swap reloads `seen`; a tile another thread made WANTED in this view, or claimed,
    // or landed meanwhile is left to it.
    while (state_in(seen) == TileState::FREE || is_stale(seen, view)) {
        const bool took = word.compare_exchange_weak(seen, wanted_in(view), std::memory_order_acq_rel, std::memory_order_acquire);
        if (!took) continue;
        if (state_in(seen) == TileState::WANTED) return;   // already queued: its entry serves the new view
        try {
            _wanted.push(tile);   // queued once, by the thread whose compare-and-swap took it from FREE
        } catch (const std::bad_alloc&) {
            // Back to FREE, so a later read queues it, unless a request claimed it meanwhile.
            std::uint64_t queued = wanted_in(view);
            static_cast<void>(word.compare_exchange_strong(queued, word_of(TileState::FREE), std::memory_order_acq_rel));
            throw;
        }
        return;
    }
}

// RTM Phantom_10
bool RemoteSlide_t::let_go(Iris::TileIndex tile)
{
    std::atomic_ref<std::uint64_t> word(_opened->states[tile]);
    std::uint64_t seen = word.load(std::memory_order_acquire);
    const std::uint64_t view = _view.load(std::memory_order_acquire);
    if (!is_stale(seen, view)) return false;
    // Kept for the report before the tile is set FREE, so a tile set FREE is reported whenever a report can be
    // kept: its queue entry is consumed, and a tile FREE and unreported would leave its caller awaiting it. A
    // report of a tile a read wants again meanwhile only has its caller read it again.
    try {
        _released.push(place_of(tile));
    } catch (const std::bad_alloc&) {
        // No report could be kept. The tile is set FREE all the same, so a later read or want_tiles wants it and
        // queues it anew, where a tile left WANTED with its queue entry consumed would never be fetched; the
        // throw reaches the fetch's caller, which so learns that a report was lost.
        while (is_stale(seen, view)) {
            const bool freed = word.compare_exchange_weak(seen, word_of(TileState::FREE), std::memory_order_acq_rel, std::memory_order_acquire);
            if (freed) break;
        }
        throw;
    }
    // A lost compare-and-swap reloads `seen`: a read or want_tiles may have wanted it again meanwhile.
    while (is_stale(seen, view)) {
        const bool freed = word.compare_exchange_weak(seen, word_of(TileState::FREE), std::memory_order_acq_rel, std::memory_order_acquire);
        if (freed) return true;
    }
    return false;
}

// RTM Phantom_03, Phantom_07, Phantom_10
bool RemoteSlide_t::claim(Iris::TileIndex tile, std::uint64_t identity, Claim from) noexcept
{
    std::atomic_ref<std::uint64_t> word(_opened->states[tile]);
    std::uint64_t seen = word.load(std::memory_order_acquire);
    // A lost compare-and-swap reloads `seen`: a reader may have made the tile WANTED meanwhile, which
    // this fetch may still claim; any other state belongs to another fetch.
    const auto claimable = [from](std::uint64_t state) noexcept {
        return state_in(state) == TileState::WANTED || (from == Claim::WANTED_OR_FREE && state_in(state) == TileState::FREE);
    };
    while (claimable(seen))
        if (word.compare_exchange_weak(seen, getting(identity), std::memory_order_acq_rel, std::memory_order_acquire)) return true;
    return false;
}

// RTM Phantom_10
Iris::TileIndex RemoteSlide_t::global_of(const RemoteTile& tile) const
{
    const Iris::Extent& extent = _opened->slide.abstraction().tileTable.extent;
    const auto& layers = extent.layers;
    if (tile.layer >= layers.size()) throw ResultFailure(codec_failure(SlideError::REMOTE_FETCH_FAILED, "the remote slide " + shown_source(_source) +
        ": want_tiles named layer " + std::to_string(tile.layer) + ", past its " + std::to_string(layers.size()) + " layers"));
    const std::uint64_t tiles = std::uint64_t {layers[tile.layer].xTiles} * layers[tile.layer].yTiles;
    if (tile.tile >= tiles) throw ResultFailure(codec_failure(SlideError::REMOTE_FETCH_FAILED, "the remote slide " + shown_source(_source) +
        ": want_tiles named tile " + std::to_string(tile.tile) + " of layer " + std::to_string(tile.layer) + ", past its " +
        std::to_string(tiles) + " tiles"));
    return static_cast<Iris::TileIndex>(first_global_tile(extent, tile.layer) + tile.tile);
}

// RTM Phantom_10
void RemoteSlide_t::want(std::span<const RemoteTile> tiles, std::vector<RemoteTile>& released)
{
    // Every tile named is checked before any is wanted, so a refusal changes nothing.
    std::vector<Iris::TileIndex> globals;
    globals.reserve(tiles.size());
    for (const RemoteTile& tile : tiles) globals.push_back(global_of(tile));
    // The new view's tiles are wanted in it before it is published, so a fetch that reads the new view
    // never finds one of them wanted only in an earlier view; one thread calls want_tiles at a time.
    const std::uint64_t view = _view.load(std::memory_order_relaxed) + 1;
    for (const Iris::TileIndex global : globals)
        if (_opened->remote[global].offset != NULL_TILE) want_tile(global, view);
    _view.store(view, std::memory_order_release);
    // Room for one more before each pop, so a report taken from the queue is never lost to a failed append.
    Iris::FIFO::Queue<RemoteTile>::Consumer reports(_released);
    released.reserve(released.size() + 1);
    for (std::optional<RemoteTile> tile = reports.pop(); tile; tile = reports.pop()) {
        released.push_back(*tile);
        released.reserve(released.size() + 1);
    }
}

std::uint16_t RemoteSlide_t::layer_planes(Iris::TileIndex tile) const
{
    return _opened->slide.abstraction().tileTable.planes[place_of(tile).layer];
}

/// The layer of global tile @p tile and its index within the layer.
RemoteTile RemoteSlide_t::place_of(Iris::TileIndex tile) const
{
    // IFE's global tile indexing numbers every tile of a layer before the next layer's.
    const auto& layers = _opened->slide.abstraction().tileTable.extent.layers;
    std::uint64_t first = 0;
    for (std::size_t layer = 0; layer < layers.size(); ++layer) {
        const std::uint64_t tiles = std::uint64_t {layers[layer].xTiles} * layers[layer].yTiles;
        if (tile < first + tiles) return {.layer = static_cast<std::uint32_t>(layer), .tile = static_cast<std::uint32_t>(tile - first)};
        first += tiles;
    }
    throw std::out_of_range("global tile " + std::to_string(tile) + " is past the slide's " + std::to_string(first) + " tiles");
}

std::span<std::byte> RemoteSlide_t::destination(Iris::File::Offset at, Iris::File::Size size) const noexcept
{
    return {reinterpret_cast<std::byte*>(_arena.base()) + at, static_cast<std::size_t>(size)};
}

// RTM Phantom_04
/// The bytes a request for tiles may span: RemoteSlideDesc's request size, or one sized from the link
/// (LINK_REQUEST_FLOOR). Until both measures hold a landed request's, the request size is the floor's,
/// LINK_REQUEST_FLOOR to LINK_REQUEST_SPREAD times it: before any request has landed, and when a relaxed
/// read sees one measure noted and not yet the other.
RequestBytes RemoteSlide_t::request_size() const noexcept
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
void RemoteSlide_t::time_request(const detail::Request& request) noexcept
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
Slide RemoteSlide_t::slide(const RemoteSlide& self)
{
    switch (_stage.load(std::memory_order_acquire)) {
        case Stage::HEADER_WANTED:
        case Stage::HEADER_GETTING:
        case Stage::STRUCTURE_WANTED:
        case Stage::STRUCTURE_GETTING:
            return nullptr;   // not open yet
        case Stage::OPEN:
            return Slide(self, &_opened->slide);   // shares the phantom's ownership
        case Stage::REFUSED:
            throw ResultFailure(_refusal);
    }
    throw std::logic_error("the phantom's opening stage is not one this build knows");
}

// RTM Phantom_01, Phantom_07
void RemoteSlide_t::await_opening(const RemoteSlide& self, Slide& slide)
{
    // Opening is not a hot path: a local slide's open waits on its file the same way. Only the opener
    // reads _opening_failure, after the acquire load that sees the stage its writer published.
    Stage stage = _stage.load(std::memory_order_acquire);
    while (stage == Stage::HEADER_GETTING || stage == Stage::STRUCTURE_GETTING) {
        _stage.wait(stage, std::memory_order_acquire);
        stage = _stage.load(std::memory_order_acquire);
    }
    if (_opening_failure.failed()) throw ResultFailure(std::exchange(_opening_failure, Iris::Result::success()));
    slide = this->slide(self);
}

// RTM Phantom_06, Phantom_07
PhantomTile RemoteSlide_t::tile(std::uint64_t global)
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
    // Wanted from now on, as of the latest view, and queued once, by the reader whose compare-and-swap wins.
    want_tile(tile, _view.load(std::memory_order_acquire));
    return {};
}

// ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~ //
// MARK: - The boundary
// ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~ //

// RTM Phantom_01
Iris::Result detail::create_remote_slide(const RemoteSlideDesc& desc, RemoteSlide& phantom) noexcept
{
    const auto not_made = [&desc](SlideError code, const std::string& why) {
        return codec_failure(code, "the remote slide " + shown_source(desc.source) + " was not opened: " + why);
    };
    try {
        if (desc.request_size && (desc.request_size->most == 0 || desc.request_size->least > desc.request_size->most)) return not_made(SlideError::REMOTE_FETCH_FAILED,
            "a request size of at least " + std::to_string(desc.request_size->least) + " and at most " + std::to_string(desc.request_size->most) +
            " bytes: its most must be above 0 and no less than its least");
        phantom = std::make_shared<RemoteSlide_t>(desc);
        return Iris::Result::success();
    } catch (const std::exception& e) {
        return not_made(SlideError::REMOTE_FETCH_FAILED, e.what());
    } catch (...) {
        return not_made(SlideError::REMOTE_FETCH_FAILED, "an exception of an unknown type");
    }
}

// RTM Phantom_04
Iris::Result detail::next_fetch(const RemoteSlide& phantom, FetchRequest& request) noexcept
{
    try {
        if (!phantom) return codec_failure(SlideError::REMOTE_FETCH_FAILED, "no remote slide was given to fetch for");
        phantom->next(phantom, request);
        return Iris::Result::success();
    } catch (const ResultFailure& failure) {
        return failure.result();
    } catch (const std::exception& e) {
        return codec_failure(SlideError::REMOTE_FETCH_FAILED, std::string("the remote slide's next request was not made: ") + e.what());
    } catch (...) {
        return codec_failure(SlideError::REMOTE_FETCH_FAILED, "the remote slide's next request was not made: an exception of an unknown type");
    }
}

// RTM Phantom_06
Iris::Result detail::await_opening(const RemoteSlide& phantom, Slide& slide) noexcept
{
    try {
        if (!phantom) return codec_failure(SlideError::REMOTE_FETCH_FAILED, "no remote slide was given to open");
        phantom->await_opening(phantom, slide);
        return Iris::Result::success();
    } catch (const ResultFailure& failure) {
        return failure.result();
    } catch (const std::exception& e) {
        return codec_failure(SlideError::REMOTE_FETCH_FAILED, std::string("the remote slide was not opened: ") + e.what());
    } catch (...) {
        return codec_failure(SlideError::REMOTE_FETCH_FAILED, "the remote slide was not opened: an exception of an unknown type");
    }
}

// RTM Phantom_06
Iris::Result detail::remote_of(const Slide& slide, RemoteSlide& phantom) noexcept
{
    if (!slide) return codec_failure(SlideError::REMOTE_FETCH_FAILED, "no slide was given");
    // The slide's ownership is the phantom's (RemoteSlide_t::slide), so the phantom shares it.
    phantom = slide->phantom() ? RemoteSlide(slide, slide->phantom()) : nullptr;
    return Iris::Result::success();
}

// RTM Phantom_05
namespace {
Iris::Result dropped()
{
    return codec_failure(SlideError::REMOTE_FETCH_FAILED, "the request was dropped before its network function completed it");
}
} // namespace

FetchCompletion& FetchCompletion::operator=(FetchCompletion&& other) noexcept
{
    if (this == &other) return *this;
    // The request this completion held is dropped: it completes as failed, so it is asked for again.
    if (_remote) static_cast<void>((*this)(dropped()));
    _remote = std::move(other._remote);
    _request = other._request;
    return *this;
}

FetchCompletion::~FetchCompletion()
{
    if (_remote) static_cast<void>((*this)(dropped()));
}

Iris::Result FetchCompletion::operator()(const Iris::Result& fetched) noexcept
{
    // Moved out first, which leaves _remote empty, so a second call finds the completion empty.
    const RemoteSlide remote = std::move(_remote);
    if (!remote) return codec_failure(SlideError::REMOTE_FETCH_FAILED, "this request was already completed: a completion is called once");
    try {
        remote->complete(_request, fetched);
        return Iris::Result::success();
    } catch (const ResultFailure& failure) {
        return failure.result();
    } catch (const std::exception& e) {
        return codec_failure(SlideError::REMOTE_FETCH_FAILED, std::string("the request was not landed: ") + e.what());
    } catch (...) {
        remote->abandon_opening(_request);   // an opener waits on the stage this refusal publishes
        return codec_failure(SlideError::REMOTE_FETCH_FAILED, "the request was not landed: an exception of an unknown type");
    }
}

// RTM Phantom_09
Iris::Result FetchCompletion::on_received(Size received) noexcept
{
    if (!_remote) return codec_failure(SlideError::REMOTE_FETCH_FAILED,
        "this request was already completed: the bytes received are said before the completion");
    try {
        _remote->receive(_request, received);
        return Iris::Result::success();
    } catch (const ResultFailure& failure) {
        return failure.result();
    } catch (const std::exception& e) {
        return codec_failure(SlideError::REMOTE_FETCH_FAILED, std::string("the tiles received were not landed: ") + e.what());
    } catch (...) {
        return codec_failure(SlideError::REMOTE_FETCH_FAILED, "the tiles received were not landed: an exception of an unknown type");
    }
}

// RTM Phantom_09
Iris::Result detail::take_tiles_received(const RemoteSlide& phantom, std::vector<RemoteTile>& tiles) noexcept
{
    try {
        if (!phantom) return codec_failure(SlideError::REMOTE_FETCH_FAILED, "no remote slide was given to drain");
        phantom->take_received(tiles);
        return Iris::Result::success();
    } catch (const std::exception& e) {
        return codec_failure(SlideError::REMOTE_FETCH_FAILED, std::string("the tiles received were not drained: ") + e.what());
    } catch (...) {
        return codec_failure(SlideError::REMOTE_FETCH_FAILED, "the tiles received were not drained: an exception of an unknown type");
    }
}
// RTM Phantom_10
Iris::Result detail::want(const RemoteSlide& phantom, std::span<const RemoteTile> wanted, std::vector<RemoteTile>& released) noexcept
{
    try {
        if (!phantom) return codec_failure(SlideError::REMOTE_FETCH_FAILED, "no remote slide was given to want tiles of");
        phantom->want(wanted, released);
        return Iris::Result::success();
    } catch (const ResultFailure& failure) {
        return failure.result();
    } catch (const std::exception& e) {
        return codec_failure(SlideError::REMOTE_FETCH_FAILED, std::string("the tiles were not wanted: ") + e.what());
    } catch (...) {
        return codec_failure(SlideError::REMOTE_FETCH_FAILED, "the tiles were not wanted: an exception of an unknown type");
    }
}
} // namespace IrisSlide
