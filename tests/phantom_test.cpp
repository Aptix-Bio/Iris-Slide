// Copyright (c) 2026 Aptix Bio
//
// RTM Phantom_01, Phantom_03, Phantom_04, Phantom_05, Phantom_06, Phantom_07, Phantom_09, Phantom_10, Phantom_11
// PhantomSlide_20 (ARCHITECTURE D13): a remote slide read through its phantom. The slides are written
// through IFE's Builder in the test and served from a copy of their bytes by a network function in the test,
// which writes each requested range into the phantom's arena and calls the request's completion. Two
// slides: JPEG layers of 2 x 2 and 4 x 4 tiles at 128 pixels, each tile flat at its own level,
// appended in shuffled order so a tile's place in the file is not its index, one tile not encoded;
// and a Z-stacked AV1 layer of 2 x 2 tiles. Each of its tiles is one AV1 stream whose three focal
// planes are the stream's successive frames, as a video codec codes them, and IFE writes its tile
// frame (TILE_PIXEL_DATA, a short header recording the tile's index and plane count) just before each stream.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <numeric>
#include <random>
#include <span>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "IFE_Builder.hpp"
#include "IFE_Bytes.hpp"
#include "IFE_Primitives.hpp"
#include "IrisBuffer.hpp"
#include "IrisMemory.hpp"
#include "IrisSlideCore.hpp"
#include "IrisSlideGeometry.hpp"
#include "IrisSlidePriv.hpp"   // shown_source, the redaction every remote message takes
#include "IrisSlideRemote.hpp"
#include "IrisSlideTiles.hpp"
#include "encoder_test_support.hpp"
#include "tile_streams.hpp"

using Catch::Matchers::ContainsSubstring;

namespace {
using IrisSlide::ByteRange;
using Iris::File::FileError;
/// IFE's own code for a refusal the phantom forwards (D12): its domain and the FileError named.
bool is_ife(const Iris::Result& result, FileError code)
{
    return result.domain == Iris::Domain::IRIS_FILE_EXTENSION && result.code == static_cast<std::uint32_t>(code);
}
using IrisSlide::FetchRequest;
using Remote = std::vector<std::byte>;

struct Grid {
    std::uint32_t across = 0;
    std::uint32_t down   = 0;
};
constexpr std::uint16_t JPEG_LENGTH = 128;
constexpr std::array<Grid, 2> JPEG_LAYERS {{{2, 2}, {4, 4}}};
constexpr std::uint32_t JPEG_TILES = 2 * 2 + 4 * 4;
constexpr Iris::TileIndex NOT_ENCODED = 9;                 // layer 1, tile 5
constexpr std::uint8_t LEVEL_FIRST = 20, LEVEL_STEP = 10;  // tile g flat at LEVEL_FIRST + LEVEL_STEP * g
constexpr std::array<Grid, 1> STACK_LAYERS {{{2, 2}}};
constexpr std::uint32_t STACK_TILES = 2 * 2;
constexpr std::uint32_t SEED = 20261207;
constexpr std::array<Grid, 2> WIDE_LAYERS {{{2, 2}, {8, 8}}};
constexpr std::uint32_t WIDE_TILES = 2 * 2 + 8 * 8;
constexpr std::size_t WIDE_TILE = std::size_t {32} << 10;
/// The round trip a test's network function waits before each reply, standing in for a link whose round trip
/// outlasts its transfers; long beside a scheduler's oversleep, so the requests it sizes grow regardless.
constexpr auto ROUND_TRIP = std::chrono::milliseconds(50);
/// The opening's requests: the header and summary, then the span of blocks the summary names; and, for
/// a slide written without the summary, the header, the span from the tile table, then the blocks the
/// tile table names below it.
constexpr std::size_t OPENING_REQUESTS = 2;
constexpr std::size_t OPENING_REQUESTS_WITHOUT_SUMMARY = 3;
/// A few JPEG tiles a request, so every tile wanted takes fewer requests than tiles.
constexpr IrisSlide::RequestBytes REQUEST_SIZE {.least = 0, .most = 4096};
/// Long enough for a fetch thread to land every tile of a stub slide many times over.
constexpr auto PATIENCE = std::chrono::seconds(30);
constexpr std::size_t READERS = 4, FETCHERS = 4;

/// The layer of global tile @p global and its index within the layer: IFE's global tile indexing
/// numbers every tile of a layer before the next layer's.
std::pair<std::uint32_t, std::uint32_t> place_of(std::span<const Grid> layers, Iris::TileIndex global)
{
    std::uint32_t layer = 0;
    while (global >= layers[layer].across * layers[layer].down) {
        global -= layers[layer].across * layers[layer].down;
        ++layer;
    }
    return {layer, global};
}

/// The structure after the tiles, as the encoder lays it: tile offsets, layer extents, tile table and
/// metadata, then the header and summary the Builder fills.
void finish(Iris::File::Builder& builder, Iris::Encoding encoding, std::span<const Grid> layers, std::uint16_t length,
            std::uint16_t planes)
{
    using namespace Iris::File::Serialization;
    std::vector<LayerExtentEntry> extents;
    float scale = 1.F;
    for (const Grid& grid : layers) {
        extents.push_back({.X_TILES = grid.across, .Y_TILES = grid.down, .SCALE = scale, .Z_PLANES = planes});
        scale *= 2.F;
    }
    const Iris::File::Offset offsets_at = builder->append(TileOffsetsCreateInfo {.entries = builder.tile_offsets()});
    const Iris::File::Offset extents_at = builder->append(LayerExtentsCreateInfo {.entries = extents});
    const Iris::File::Offset table = builder->append(TileTableCreateInfo {
        .ENCODING = static_cast<Iris::File::constants::TileEncodings>(encoding),
        .FORMAT = Iris::File::constants::PixelFormats::FORMAT_R8G8B8A8,
        .TILE_OFFSETS_OFFSET = offsets_at, .LAYER_EXTENTS_OFFSET = extents_at,
        .X_EXTENT = layers.back().across * length, .Y_EXTENT = layers.back().down * length, .TILE_LENGTH = length});
    builder.finalize({.tileTable = table, .metadata = builder->append(MetadataCreateInfo {})});
}

Iris::Extent extent_of(std::span<const Grid> layers, std::uint16_t length)
{
    Iris::Extent extent {.width = layers.back().across * length, .height = layers.back().down * length};
    for (const Grid& grid : layers) extent.layers.push_back({.xTiles = grid.across, .yTiles = grid.down});
    return extent;
}

/// The JPEG slide, with IFE's file summary unless @p summary is false.
std::filesystem::path write_jpeg_slide(const std::filesystem::path& folder, bool summary = true)
{
    const std::filesystem::path path = folder / "remote_jpeg.iris";
    auto builder = Iris::File::Builder::create({.filepath = path, .summary = summary});
    builder.set_tile_table({.encoding = Iris::TILE_ENCODING_JPEG, .format = Iris::FORMAT_R8G8B8A8,
                            .extent = extent_of(JPEG_LAYERS, JPEG_LENGTH), .planes = {1, 1}, .tileLength = JPEG_LENGTH});
    std::array<Iris::TileIndex, JPEG_TILES> order {};
    std::iota(order.begin(), order.end(), 0U);
    std::shuffle(order.begin(), order.end(), std::mt19937(SEED));
    for (const Iris::TileIndex global : order) {
        const auto [layer, tile] = place_of(JPEG_LAYERS, global);
        if (global == NOT_ENCODED) {
            builder.append_null_tile(layer, tile);
            continue;
        }
        const tile_streams::Stream stream = tile_streams::flat_jpeg(JPEG_LENGTH, std::uint8_t(LEVEL_FIRST + LEVEL_STEP * global));
        builder.append_tile(layer, tile, stream.data(), stream.size(), 0);
    }
    finish(builder, Iris::TILE_ENCODING_JPEG, JPEG_LAYERS, JPEG_LENGTH, 1);
    return path;
}

/// The Z-stack: every tile the same AV1 stream of three focal planes, IFE's tile frame before each naming its own tile.
std::filesystem::path write_stack_slide(const std::filesystem::path& folder)
{
    const std::filesystem::path path = folder / "remote_stack.iris";
    constexpr auto LENGTH = static_cast<std::uint16_t>(IrisSlide::RECUT_TILE);
    auto builder = Iris::File::Builder::create({.filepath = path});
    builder.set_tile_table({.encoding = Iris::TILE_ENCODING_AV1, .format = Iris::FORMAT_R8G8B8A8,
                            .extent = extent_of(STACK_LAYERS, LENGTH), .planes = {tile_streams::STACK}, .tileLength = LENGTH});
    const tile_streams::Stream stream = tile_streams::stack_av1();
    for (std::uint32_t tile = 0; tile < STACK_TILES; ++tile) builder.append_tile(0, tile, stream.data(), stream.size(), tile_streams::STACK);
    finish(builder, Iris::TILE_ENCODING_AV1, STACK_LAYERS, LENGTH, tile_streams::STACK);
    return path;
}

/// A slide whose tiles span far more than the least a request takes: every tile WIDE_TILE
/// bytes, appended in global order. Their bytes are no JPEG stream, which a fetch never decodes.
std::filesystem::path write_wide_slide(const std::filesystem::path& folder)
{
    const std::filesystem::path path = folder / "remote_wide.iris";
    auto builder = Iris::File::Builder::create({.filepath = path});
    builder.set_tile_table({.encoding = Iris::TILE_ENCODING_JPEG, .format = Iris::FORMAT_R8G8B8A8,
                            .extent = extent_of(WIDE_LAYERS, JPEG_LENGTH), .planes = {1, 1}, .tileLength = JPEG_LENGTH});
    for (Iris::TileIndex global = 0; global < WIDE_TILES; ++global) {
        const auto [layer, tile] = place_of(WIDE_LAYERS, global);
        const std::vector<std::uint8_t> stream(WIDE_TILE, static_cast<std::uint8_t>(global));
        builder.append_tile(layer, tile, stream.data(), stream.size(), 0);
    }
    finish(builder, Iris::TILE_ENCODING_JPEG, WIDE_LAYERS, JPEG_LENGTH, 1);
    return path;
}

/// The slide's bytes as the store serves them, read through a read-only mapping.
Remote remote_of(const std::filesystem::path& path)
{
    Iris::Memory mapping;
    REQUIRE(Iris::create_memory({.filepath = path, .read_only = true}, mapping).succeeded());
    const auto* first = reinterpret_cast<const std::byte*>(mapping.base());
    return {first, first + std::filesystem::file_size(path)};
}

IrisSlide::Slide open_local(const std::filesystem::path& path)
{
    IrisSlide::Slide slide = IrisSlide::open_slide({.filePath = path.string()});
    REQUIRE(slide);
    return slide;
}

/// Writes @p request's range of @p remote, from @p shift bytes later, into its destination one byte at
/// a time: ThreadSanitizer on macOS does not see writes made through memcpy, and the eight-thread test
/// needs it to see these.
void write_range(const Remote& remote, const FetchRequest& request, std::size_t shift = 0)
{
    for (std::size_t at = 0; at < request.range.size; ++at)
        request.destination[at] = remote[request.range.offset + shift + at];
}

/// Writes bytes [@p from, @p to) of @p request's range into its destination, one byte at a time, as
/// write_range does: a piece of the reply, as a network function reading it in pieces receives it.
void write_part(const Remote& remote, const FetchRequest& request, std::size_t from, std::size_t to)
{
    for (std::size_t at = from; at < to; ++at) request.destination[at] = remote[request.range.offset + at];
}

/// One fetch_tiles whose network function writes the range and completes at once, into @p landed.
bool fetch_once(const IrisSlide::Slide& slide, const Remote& remote, Iris::Result& landed, std::size_t shift = 0)
{
    bool requested = false;
    const Iris::Result taken = IrisSlide::fetch_tiles(
        slide,
        [&remote, &landed, shift](FetchRequest&& request) noexcept {
            write_range(remote, request, shift);
            landed = request.complete(Iris::Result::success());
        },
        requested);
    INFO(taken.message);
    REQUIRE(taken.succeeded());
    return requested;
}

/// fetch_tiles until nothing is requested, every request arriving; the number of requests.
std::uint32_t drain(const IrisSlide::Slide& slide, const Remote& remote)
{
    std::uint32_t requests = 0;
    Iris::Result landed = Iris::Result::success();
    bool requested = fetch_once(slide, remote, landed);
    while (requested) {
        INFO(landed.message);
        REQUIRE(landed.succeeded());
        ++requests;
        REQUIRE(requests <= JPEG_TILES);   // a slide that asks forever fails here
        requested = fetch_once(slide, remote, landed);
    }
    return requests;
}

/// A network function serving @p remote: it records each range in @p asked, writes it and completes at once;
/// a range past the file fails, as a store's does.
auto serving(const Remote& remote, std::vector<ByteRange>& asked)
{
    return [&remote, &asked](FetchRequest&& request) noexcept {
        asked.push_back(request.range);
        // A store answers no byte past its file, as a range request past the end fails.
        if (request.range.offset + request.range.size > remote.size()) {
            static_cast<void>(request.complete(Iris::Result::failure(Iris::Domain::IRIS_SLIDE, IrisSlide::SlideError::REMOTE_FETCH_FAILED,
                "the range runs past the " + std::to_string(remote.size()) + "-byte file")));
            return;
        }
        write_range(remote, request);
        static_cast<void>(request.complete(Iris::Result::success()));
    };
}

/// open_remote_slide of @p remote with @p info through a network function
/// serving it, each range asked for recorded in @p asked.
Iris::Result open_serving(const Remote& remote, IrisSlide::RemoteSlideDesc info, std::vector<ByteRange>& asked,
                          IrisSlide::Slide& slide)
{
    return IrisSlide::open_remote_slide(info, serving(remote, asked), slide);
}

struct Opened {
    IrisSlide::Slide slide;
};
/// @p remote opened with @p info, each opening request recorded in @p asked.
Opened open_described(const Remote& remote, const IrisSlide::RemoteSlideDesc& info, std::vector<ByteRange>& asked)
{
    Opened opened;
    const Iris::Result result = open_serving(remote, info, asked, opened.slide);
    INFO(result.message);
    REQUIRE(result.succeeded());
    REQUIRE(opened.slide);
    return opened;
}
Opened open_described(const Remote& remote, const IrisSlide::RemoteSlideDesc& info)
{
    std::vector<ByteRange> asked;
    return open_described(remote, info, asked);
}
/// @p remote opened with REQUEST_SIZE, each opening request recorded in @p asked.
Opened open_remote(const Remote& remote, std::vector<ByteRange>& asked)
{
    return open_described(remote, {.request_size = REQUEST_SIZE}, asked);
}
Opened open_remote(const Remote& remote)
{
    std::vector<ByteRange> asked;
    return open_remote(remote, asked);
}

/// Takes the slide's next request without completing it.
FetchRequest hold_next(const IrisSlide::Slide& slide)
{
    FetchRequest held;
    bool requested = false;
    const Iris::Result taken = IrisSlide::fetch_tiles(
        slide, [&held](FetchRequest&& request) noexcept { held = std::move(request); }, requested);
    INFO(taken.message);
    REQUIRE(taken.succeeded());
    REQUIRE(requested);
    return held;
}
/// Whether @p a and @p b hold the same bytes, compared one byte at a time: std::equal on bytes calls
/// memcmp, whose reads ThreadSanitizer on macOS does not see, and the eight-thread test needs it to see
/// these reads of landed bytes.
bool same_bytes(const Iris::Buffer& a, const Iris::Buffer& b)
{
    if (!a || !b) return !a && !b;
    if (a->size() != b->size()) return false;
    const auto* left = static_cast<const std::uint8_t*>(a->data());
    const auto* right = static_cast<const std::uint8_t*>(b->data());
    for (std::size_t at = 0; at < a->size(); ++at)
        if (left[at] != right[at]) return false;
    return true;
}

constexpr std::uint64_t HEADER_AND_SUMMARY =
    Iris::File::blocks::FILE_HEADER::header_size + Iris::File::blocks::FILE_SUMMARY::header_size;

/// Room for every wanted tile of a test's request in one, and no padding: a request carries exactly the
/// tiles queued.
constexpr IrisSlide::RequestBytes WHOLE_RUN {.least = 0, .most = std::size_t {1} << 20};

/// The bytes of @p range, from its first, through the end of wide tile @p global's stream: write_wide_slide
/// fills each tile's WIDE_TILE bytes with its global index.
Iris::File::Size through_wide(const Remote& remote, const ByteRange& range, Iris::TileIndex global)
{
    const auto first = remote.begin() + static_cast<std::ptrdiff_t>(range.offset);
    const auto last = first + static_cast<std::ptrdiff_t>(range.size);
    const auto run = std::search_n(first, last, WIDE_TILE, static_cast<std::byte>(global));
    REQUIRE(run != last);
    return static_cast<Iris::File::Size>(run - first) + WIDE_TILE;
}

/// Whether the finest wide layer's @p tile reads resident.
bool is_resident(const IrisSlide::Slide& slide, std::uint32_t layer, std::uint32_t tile)
{
    IrisSlide::TileGetInfo got;
    REQUIRE(IrisSlide::get_tile({.slide = slide, .layer = layer, .tile = tile}, got).succeeded());
    return got.resident;
}

/// Queues @p tiles of @p layer, each not resident yet.
void queue_tiles(const IrisSlide::Slide& slide, std::uint32_t layer, std::span<const std::uint32_t> tiles)
{
    for (const std::uint32_t tile : tiles) REQUIRE_FALSE(is_resident(slide, layer, tile));
}

constexpr std::uint32_t WIDE_FINEST = 1;
/// The finest wide layer's first tiles, one after another in the file: global tiles 4, 5 and 6.
constexpr std::array<std::uint32_t, 3> WIDE_RUN {0, 1, 2};
constexpr Iris::TileIndex WIDE_FINEST_FIRST = 2 * 2;
} // namespace

TEST_CASE("A remote slide asks for the file header and summary, then the span of blocks the summary names, then opens",
          "[Phantom_01]")
{
    const encoder_test::ScratchFolder folder("phantom");
    const std::filesystem::path path = write_jpeg_slide(folder.path);
    const Remote remote = remote_of(path);
    std::vector<ByteRange> asked;
    const Opened opened = open_remote(remote, asked);
    // The Builder above lays the tiles first and the tile offsets first after them.
    const auto* base = reinterpret_cast<const Iris::File::BYTE*>(remote.data());
    const Iris::File::Offset blocks = Iris::File::versioned_root(base, remote.size()).summary_offset().tile_offsets_offset().__offset;
    REQUIRE(asked.size() == OPENING_REQUESTS);
    CHECK(asked[0] == ByteRange {.offset = 0, .size = HEADER_AND_SUMMARY});
    CHECK(asked[1] == ByteRange {.offset = blocks, .size = remote.size() - blocks});

    const IrisSlide::Slide local = open_local(path);
    IrisSlide::SlideInfo got, expected;
    REQUIRE(IrisSlide::get_slide_info(opened.slide, got).succeeded());
    REQUIRE(IrisSlide::get_slide_info(local, expected).succeeded());
    CHECK(got.encoding == expected.encoding);
    CHECK(got.format == expected.format);
    CHECK(got.extent.width == expected.extent.width);
    CHECK(got.extent.height == expected.extent.height);
    REQUIRE(got.extent.layers.size() == expected.extent.layers.size());
    for (std::size_t layer = 0; layer < got.extent.layers.size(); ++layer) {
        CHECK(got.extent.layers[layer].xTiles == expected.extent.layers[layer].xTiles);
        CHECK(got.extent.layers[layer].yTiles == expected.extent.layers[layer].yTiles);
    }
}

TEST_CASE("Opening waits for each request a network function completes on another thread, one request at a time",
          "[Phantom_01][Phantom_07]")
{
    const encoder_test::ScratchFolder folder("phantom");
    const Remote remote = remote_of(write_jpeg_slide(folder.path));
    // Each request is completed by a thread of its own a round trip later, as an asynchronous client does.
    std::vector<std::thread> completers;
    std::atomic<std::uint32_t> in_flight {0}, most_in_flight {0}, completing {0}, completed {0};
    const auto later = [&remote, &completers, &in_flight, &most_in_flight, &completing, &completed](FetchRequest&& request) noexcept {
        most_in_flight = std::max(most_in_flight.load(), ++in_flight);
        completers.emplace_back([&remote, &in_flight, &completing, &completed, held = std::move(request)]() mutable {
            std::this_thread::sleep_for(ROUND_TRIP);
            write_range(remote, held);
            --in_flight;
            ++completing;   // before the completion, which may wake the open at once
            const Iris::Result done = held.complete(Iris::Result::success());
            if (done.succeeded()) ++completed;
        });
    };
    IrisSlide::Slide slide;
    const Iris::Result opened = IrisSlide::open_remote_slide({.request_size = REQUEST_SIZE}, later, slide);
    const std::uint32_t completing_at_return = completing.load();
    for (std::thread& completer : completers) completer.join();
    INFO(opened.message);
    REQUIRE(opened.succeeded());
    CHECK(slide);
    CHECK(completers.size() == OPENING_REQUESTS);
    CHECK(completing_at_return == OPENING_REQUESTS);   // the open returned only once both were completing
    CHECK(completed.load() == OPENING_REQUESTS);
    CHECK(most_in_flight.load() == 1);
}

TEST_CASE("A request size whose least passes its most is refused naming both, before any request", "[Phantom_01]")
{
    bool asked = false;
    const auto never = [&asked](FetchRequest&&) noexcept { asked = true; };
    IrisSlide::Slide slide;
    const Iris::Result refused = IrisSlide::open_remote_slide(
        {.request_size = IrisSlide::RequestBytes {.least = 9000, .most = 8000}}, never, slide);
    CHECK(refused.failed());
    CHECK_THAT(refused.message, ContainsSubstring("a request size of at least 9000 and at most 8000"));
    CHECK_FALSE(slide);
    CHECK_FALSE(asked);
}
TEST_CASE("A slide without IFE's file summary opens in one more request, and reads as the local slide's", "[Phantom_01]")
{
    const encoder_test::ScratchFolder folder("phantom");
    const std::filesystem::path path = write_jpeg_slide(folder.path, false);
    const Remote remote = remote_of(path);
    std::vector<ByteRange> asked;
    const Opened opened = open_remote(remote, asked);
    // The header names the tile table and the metadata, the span from the lower of them runs to the end,
    // and the tile table names the tile offsets and layer extents just below it (the Builder's order above).
    const auto* base = reinterpret_cast<const Iris::File::BYTE*>(remote.data());
    const auto header = Iris::File::versioned_root(base, remote.size());
    const Iris::File::Offset table = header.tile_table_offset().__offset;
    const Iris::File::Offset offsets = header.tile_table_offset().tile_offsets_offset().__offset;
    REQUIRE(asked.size() == OPENING_REQUESTS_WITHOUT_SUMMARY);
    CHECK(asked[0] == ByteRange {.offset = 0, .size = HEADER_AND_SUMMARY});
    CHECK(asked[1] == ByteRange {.offset = table, .size = remote.size() - table});
    CHECK(asked[2] == ByteRange {.offset = offsets, .size = table - offsets});

    const IrisSlide::Slide local = open_local(path);
    for (Iris::TileIndex global = 0; global < JPEG_TILES; ++global) {
        const auto [layer, tile] = place_of(JPEG_LAYERS, global);
        IrisSlide::TileReadInfo info;
        REQUIRE(IrisSlide::get_tile_read_info({.slide = opened.slide, .layer = layer, .tile = tile}, info).succeeded());
    }
    CHECK(drain(opened.slide, remote) < JPEG_TILES - 1);
    for (Iris::TileIndex global = 0; global < JPEG_TILES; ++global) {
        const auto [layer, tile] = place_of(JPEG_LAYERS, global);
        IrisSlide::TileReadInfo got, expected;
        Iris::Buffer pixels, local_pixels;
        REQUIRE(IrisSlide::read_tile({.slide = opened.slide, .layer = layer, .tile = tile}, pixels, got).succeeded());
        REQUIRE(IrisSlide::read_tile({.slide = local, .layer = layer, .tile = tile}, local_pixels, expected).succeeded());
        CHECK(got == expected);
        CHECK(same_bytes(pixels, local_pixels));
    }
}

TEST_CASE("A file summary IFE's check refuses is refused with IFE's domain and the code of the check", "[Phantom_01]")
{
    const encoder_test::ScratchFolder folder("phantom");
    Remote remote = remote_of(write_jpeg_slide(folder.path));
    auto* base = reinterpret_cast<Iris::File::BYTE*>(remote.data());
    const auto summary = Iris::File::versioned_root(base, remote.size()).summary_offset();
    // Its VALIDATION, the block's own offset, made wrong.
    Iris::File::store<std::uint64_t>(base + summary.__offset + Iris::File::blocks::FILE_SUMMARY::offset::VALIDATION,
                                     summary.__offset + 1);
    std::vector<ByteRange> asked;
    IrisSlide::Slide slide;
    const Iris::Result landed = open_serving(remote, {.request_size = REQUEST_SIZE}, asked, slide);
    CHECK(asked.size() == 1);   // the header and summary
    CHECK(landed.failed());
    CHECK(is_ife(landed, FileError::BAD_VALIDATION));
    CHECK_THAT(landed.message, ContainsSubstring("FILE_SUMMARY"));
    CHECK_FALSE(slide);
}

TEST_CASE("The file's size comes from its header: too short or past what the build addresses is refused, past the file fails the read",
          "[Phantom_01]")
{
    const encoder_test::ScratchFolder folder("phantom");
    const Remote remote = remote_of(write_jpeg_slide(folder.path));
    // The header's FILE_SIZE, as a damaged or hostile file might record it.
    const auto recording = [&remote](std::uint64_t file_size) {
        Remote copy = remote;
        Iris::File::store<std::uint64_t>(reinterpret_cast<Iris::File::BYTE*>(copy.data()) + Iris::File::blocks::FILE_HEADER::offset::FILE_SIZE,
                                         file_size);
        return copy;
    };
    std::vector<ByteRange> asked;
    IrisSlide::Slide slide;
    const Iris::Result short_file = open_serving(recording(10), {.request_size = REQUEST_SIZE}, asked, slide);
    INFO(short_file.message);
    CHECK(short_file.code == static_cast<std::uint32_t>(IrisSlide::SlideError::REMOTE_NOT_IRIS_FILE));
    CHECK_THAT(short_file.message, ContainsSubstring("FILE_SIZE 10 bytes"));
    CHECK(asked.size() == 1);   // the header and summary alone

    constexpr std::uint64_t VAST = std::uint64_t {1} << 50;
    const Iris::Result vast = open_serving(recording(VAST), {.request_size = REQUEST_SIZE}, asked, slide);
    INFO(vast.message);
    CHECK(vast.code == static_cast<std::uint32_t>(IrisSlide::SlideError::REMOTE_FETCH_FAILED));
    CHECK_THAT(vast.message, ContainsSubstring("a file of " + std::to_string(VAST) + " bytes"));

    // Longer than the store's file: the structure's range runs past it, and the network function's own
    // failure is the open's.
    constexpr std::uint64_t LONGER = 64;
    const Iris::Result past = open_serving(recording(remote.size() + LONGER), {.request_size = REQUEST_SIZE}, asked, slide);
    INFO(past.message);
    CHECK(past.failed());
    CHECK_THAT(past.message, ContainsSubstring("past the " + std::to_string(remote.size()) + "-byte file"));
    CHECK_FALSE(slide);
}
TEST_CASE("A tile entry outside the file is refused naming the tile, its offset and its size", "[Phantom_01]")
{
    const encoder_test::ScratchFolder folder("phantom");
    Remote remote = remote_of(write_jpeg_slide(folder.path));
    constexpr std::uint32_t DAMAGED = 3;
    auto* base = reinterpret_cast<Iris::File::BYTE*>(remote.data());
    const auto entry = Iris::File::versioned_root(base, remote.size()).summary_offset().tile_offsets_offset().entry(DAMAGED);
    const std::uint64_t past = remote.size() + 100;
    const std::uint32_t size = entry.size_field();
    Iris::File::store_u40(base + entry.__offset + Iris::File::blocks::TILE_OFFSETS::TILE_OFFSET::offset::OFFSET, past);
    std::vector<ByteRange> asked;
    IrisSlide::Slide slide;
    const Iris::Result landed = open_serving(remote, {.request_size = REQUEST_SIZE}, asked, slide);
    CHECK(asked.size() == OPENING_REQUESTS);   // the header, then the structure
    CHECK(landed.failed());
    CHECK(is_ife(landed, FileError::BAD_TILE_ENTRY));   // as IFE's lift refuses it for a local slide
    CHECK_THAT(landed.message, ContainsSubstring("tile " + std::to_string(DAMAGED)) &&
                                   ContainsSubstring(std::to_string(past)) && ContainsSubstring(std::to_string(size)));
}

TEST_CASE("A tile read before its request lands is not resident and nothing is read; landed, it reads as the local slide's",
          "[Phantom_06]")
{
    const encoder_test::ScratchFolder folder("phantom");
    const std::filesystem::path path = write_jpeg_slide(folder.path);
    const Remote remote = remote_of(path);
    const Opened opened = open_remote(remote);
    const IrisSlide::Slide local = open_local(path);
    // A tile not encoded is resident with nothing in it, and asks for nothing.
    const auto [null_layer, null_tile] = place_of(JPEG_LAYERS, NOT_ENCODED);
    IrisSlide::TileGetInfo got;
    REQUIRE(IrisSlide::get_tile({.slide = opened.slide, .layer = null_layer, .tile = null_tile}, got).succeeded());
    CHECK(got.resident);
    CHECK(got.z_planes == 0);
    CHECK(drain(opened.slide, remote) == 0);

    const IrisSlide::TileReadDesc desc {.slide = opened.slide, .layer = 1, .tile = 2};
    REQUIRE(IrisSlide::get_tile(desc, got).succeeded());
    CHECK_FALSE(got.resident);
    CHECK_FALSE(got.stream);
    CHECK(got.bytes == 0);
    IrisSlide::TileReadInfo info;
    Iris::Buffer pixels;
    REQUIRE(IrisSlide::read_tile(desc, pixels, info).succeeded());
    CHECK_FALSE(info.resident);
    CHECK(info.bytes == 0);
    CHECK_FALSE(pixels);

    CHECK(drain(opened.slide, remote) == 1);   // the one tile wanted, in one request
    IrisSlide::TileReadInfo expected;
    Iris::Buffer local_pixels;
    REQUIRE(IrisSlide::read_tile({.slide = local, .layer = 1, .tile = 2}, local_pixels, expected).succeeded());
    const Iris::Result read = IrisSlide::read_tile(desc, pixels, info);
    INFO(read.message);
    REQUIRE(read.succeeded());
    CHECK(info == expected);
    CHECK(same_bytes(pixels, local_pixels));
}

TEST_CASE("Every tile read remotely decodes to the local slide's pixels, in fewer requests than tiles",
          "[Phantom_04][Phantom_05][Phantom_06]")
{
    const encoder_test::ScratchFolder folder("phantom");
    const std::filesystem::path path = write_jpeg_slide(folder.path);
    const Remote remote = remote_of(path);
    const Opened opened = open_remote(remote);
    const IrisSlide::Slide local = open_local(path);
    for (Iris::TileIndex global = 0; global < JPEG_TILES; ++global) {
        const auto [layer, tile] = place_of(JPEG_LAYERS, global);
        IrisSlide::TileReadInfo info;
        REQUIRE(IrisSlide::get_tile_read_info({.slide = opened.slide, .layer = layer, .tile = tile}, info).succeeded());
    }
    // Each request says how many tiles it carries, and every encoded tile lands in exactly one.
    std::uint32_t requests = 0, carried = 0;
    bool requested = true;
    while (requested) {
        Iris::Result landed = Iris::Result::success();
        const Iris::Result taken = IrisSlide::fetch_tiles(
            opened.slide,
            [&remote, &landed, &carried](FetchRequest&& request) noexcept {
                carried += request.tiles;
                write_range(remote, request);
                landed = request.complete(Iris::Result::success());
            },
            requested);
        REQUIRE(taken.succeeded());
        REQUIRE(landed.succeeded());
        if (requested) ++requests;
        REQUIRE(requests <= JPEG_TILES);
    }
    CHECK(requests > 0);
    CHECK(requests < JPEG_TILES - 1);
    CHECK(carried == JPEG_TILES - 1);   // every tile but the one not encoded
    for (Iris::TileIndex global = 0; global < JPEG_TILES; ++global) {
        const auto [layer, tile] = place_of(JPEG_LAYERS, global);
        IrisSlide::TileReadInfo got, expected;
        Iris::Buffer pixels, local_pixels;
        const Iris::Result read = IrisSlide::read_tile({.slide = opened.slide, .layer = layer, .tile = tile}, pixels, got);
        INFO("tile " << global << ": " << read.message);
        REQUIRE(read.succeeded());
        REQUIRE(IrisSlide::read_tile({.slide = local, .layer = layer, .tile = tile}, local_pixels, expected).succeeded());
        CHECK(got == expected);
        CHECK(same_bytes(pixels, local_pixels));
    }
}

TEST_CASE("A request landed one byte off on a Z-stacked layer is refused naming the tile, and is asked for again",
          "[Phantom_05]")
{
    const encoder_test::ScratchFolder folder("phantom");
    const std::filesystem::path path = write_stack_slide(folder.path);
    const Remote remote = remote_of(path);
    const Opened opened = open_remote(remote);
    constexpr std::uint32_t TILE = 1;
    const IrisSlide::TileReadDesc desc {.slide = opened.slide, .tile = TILE};
    IrisSlide::TileGetInfo got;
    REQUIRE(IrisSlide::get_tile(desc, got).succeeded());
    REQUIRE_FALSE(got.resident);
    Iris::Result landed = Iris::Result::success();
    REQUIRE(fetch_once(opened.slide, remote, landed, 1));
    CHECK(landed.failed());
    CHECK(is_ife(landed, FileError::BAD_TILE_ENTRY));   // as IFE's lift refuses an unframed stream
    CHECK_THAT(landed.message, ContainsSubstring("tile " + std::to_string(TILE)) && ContainsSubstring("tile frame"));
    REQUIRE(IrisSlide::get_tile(desc, got).succeeded());
    CHECK_FALSE(got.resident);

    CHECK(drain(opened.slide, remote) >= 1);   // asked for again, and landed
    const IrisSlide::Slide local = open_local(path);
    IrisSlide::TileGetInfo expected;
    REQUIRE(IrisSlide::get_tile({.slide = local, .tile = TILE}, expected).succeeded());
    REQUIRE(IrisSlide::get_tile(desc, got).succeeded());
    CHECK(got.resident);
    CHECK(got.z_planes == tile_streams::STACK);
    CHECK(same_bytes(got.stream, expected.stream));
}

TEST_CASE("An opening read failed or dropped fails the open with its Result; a second call is refused; tiles are asked for again",
          "[Phantom_05]")
{
    const encoder_test::ScratchFolder folder("phantom");
    const Remote remote = remote_of(write_jpeg_slide(folder.path));
    const IrisSlide::RemoteSlideDesc info {.request_size = REQUEST_SIZE};
    const Iris::Result broken = Iris::Result::failure(Iris::Domain::IRIS_SLIDE, IrisSlide::SlideError::REMOTE_FETCH_FAILED,
                                                      "the test's network function lost its connection");
    IrisSlide::Slide slide;
    // The header's read failed: the open returns the network function's own Result.
    const Iris::Result failed = IrisSlide::open_remote_slide(
        info, [&broken](FetchRequest&& request) noexcept { static_cast<void>(request.complete(broken)); }, slide);
    CHECK(failed.message == broken.message);
    CHECK_FALSE(slide);
    // Dropped uncalled: the open returns that it was dropped, and does not wait on it.
    const Iris::Result dropped = IrisSlide::open_remote_slide(info, [](FetchRequest&&) noexcept {}, slide);
    CHECK(dropped.failed());
    CHECK(dropped.code == static_cast<std::uint32_t>(IrisSlide::SlideError::REMOTE_FETCH_FAILED));
    CHECK_THAT(dropped.message, ContainsSubstring("dropped"));
    CHECK_FALSE(slide);
    // A completion called a second time is refused.
    std::vector<Iris::Result> twice;
    const Iris::Result opened = IrisSlide::open_remote_slide(
        info,
        [&remote, &twice](FetchRequest&& request) noexcept {
            write_range(remote, request);
            static_cast<void>(request.complete(Iris::Result::success()));
            twice.push_back(request.complete(Iris::Result::success()));
        },
        slide);
    INFO(opened.message);
    REQUIRE(opened.succeeded());
    REQUIRE(twice.size() == OPENING_REQUESTS);
    for (const Iris::Result& second : twice) {
        CHECK(second.failed());
        CHECK(second.code == static_cast<std::uint32_t>(IrisSlide::SlideError::REMOTE_FETCH_FAILED));
    }

    // A request for tiles: failed, then dropped; its tile stays not resident and is asked for again.
    const IrisSlide::TileReadDesc desc {.slide = slide, .layer = 1, .tile = 7};
    IrisSlide::TileGetInfo got;
    REQUIRE(IrisSlide::get_tile(desc, got).succeeded());
    FetchRequest tiles_request = hold_next(slide);
    const ByteRange tiles_range = tiles_request.range;
    CHECK(tiles_request.complete(broken).message == broken.message);
    { const FetchRequest held = hold_next(slide); CHECK(held.range == tiles_range); }
    REQUIRE(IrisSlide::get_tile(desc, got).succeeded());
    CHECK_FALSE(got.resident);
    CHECK(drain(slide, remote) == 1);
    REQUIRE(IrisSlide::get_tile(desc, got).succeeded());
    CHECK(got.resident);
}

TEST_CASE("Header bytes that are not an Iris file are refused with IFE's own Result, naming the source", "[Phantom_01]")
{
    const encoder_test::ScratchFolder folder("phantom");
    Remote remote = remote_of(write_jpeg_slide(folder.path));
    remote[0] = std::byte {0};   // the magic number's first byte
    std::vector<ByteRange> asked;
    IrisSlide::Slide slide;
    const Iris::Result landed = open_serving(remote, {.source = "test:damaged", .request_size = REQUEST_SIZE}, asked, slide);
    CHECK(landed.failed());
    CHECK(landed.domain == Iris::Domain::IRIS_FILE_EXTENSION);
    CHECK_THAT(landed.message, ContainsSubstring("test:damaged"));
}

TEST_CASE("A structure IFE's lift refuses is refused with IFE's own Result", "[Phantom_01]")
{
    const encoder_test::ScratchFolder folder("phantom");
    Remote remote = remote_of(write_jpeg_slide(folder.path));
    // One more tile across the first layer than the tile offsets array holds entries for.
    auto* base = reinterpret_cast<Iris::File::BYTE*>(remote.data());
    const auto extent = Iris::File::versioned_root(base, remote.size()).summary_offset().layer_extents_offset().entry(0);
    Iris::File::store<std::uint32_t>(base + extent.__offset + Iris::File::blocks::LAYER_EXTENTS::LAYER_EXTENT::offset::X_TILES,
                                     JPEG_LAYERS[0].across + 1);
    std::vector<ByteRange> asked;
    IrisSlide::Slide slide;
    const Iris::Result landed = open_serving(remote, {.request_size = REQUEST_SIZE}, asked, slide);
    CHECK(asked.size() == OPENING_REQUESTS);   // the header, then the structure
    CHECK(landed.failed());
    CHECK(landed.domain == Iris::Domain::IRIS_FILE_EXTENSION);
    CHECK_FALSE(slide);
}

TEST_CASE("A request the cache's capacity cannot hold is refused naming the sizes, and its tiles stay wanted",
          "[Phantom_04]")
{
    const encoder_test::ScratchFolder folder("phantom");
    const Remote remote = remote_of(write_jpeg_slide(folder.path));
    constexpr std::uint64_t ROOM = 1;   // the bytes kept for tiles: less than any tile
    constexpr Iris::TileIndex GLOBAL = JPEG_LAYERS[0].across * JPEG_LAYERS[0].down;   // layer 1, tile 0
    // A phantom of @p capacity, opened, its Slide in @p slide and layer 1's tile 0 read, so wanted.
    const auto wanting = [&remote](std::uint64_t capacity) {
        const IrisSlide::Slide slide = open_described(remote, {.request_size = REQUEST_SIZE, .capacity = capacity}).slide;
        IrisSlide::TileGetInfo got;
        REQUIRE(IrisSlide::get_tile({.slide = slide, .layer = 1, .tile = 0}, got).succeeded());
        REQUIRE_FALSE(got.resident);
        return slide;
    };
    // The request a slide with room for every tile asks for, from the same read.
    const IrisSlide::Slide roomy = wanting(0);
    Iris::File::Size asked_size = 0;
    bool asked = false;
    REQUIRE(IrisSlide::fetch_tiles(roomy, [&asked_size](FetchRequest&& request) noexcept { asked_size = request.range.size; }, asked)
                .succeeded());
    REQUIRE(asked);
    const IrisSlide::Slide slide = wanting(ROOM);
    for (int attempt = 0; attempt < 2; ++attempt) {   // refused, and refused again: the tile is still wanted
        bool requested = true;
        const Iris::Result taken = IrisSlide::fetch_tiles(slide, [](FetchRequest&&) noexcept {}, requested);
        CHECK(taken.failed());
        CHECK(is_ife(taken, FileError::ARENA_EXHAUSTED));   // IFE's Builder refused the claim
        CHECK_THAT(taken.message, ContainsSubstring("the request of " + std::to_string(asked_size) + " bytes around global tile " +
                                                    std::to_string(GLOBAL)) &&
                                      ContainsSubstring("past the " + std::to_string(ROOM) + " bytes kept for tiles"));
        CHECK_FALSE(requested);
    }
    IrisSlide::TileGetInfo got;
    REQUIRE(IrisSlide::get_tile({.slide = slide, .layer = 1, .tile = 0}, got).succeeded());
    CHECK_FALSE(got.resident);
}

TEST_CASE("A request is held to the room left for tiles: a cache with room for one tile lands the tile a read wanted",
          "[Phantom_04]")
{
    const encoder_test::ScratchFolder folder("phantom");
    const Remote remote = remote_of(write_wide_slide(folder.path));
    constexpr std::uint64_t ROOM = WIDE_TILE + WIDE_TILE / 4;   // one tile, and less than a second
    const IrisSlide::Slide slide = open_described(remote, {.capacity = ROOM}).slide;
    // A tile with free tiles on both sides in the file, so a request's least would take a neighbor.
    const IrisSlide::TileReadDesc desc {.slide = slide, .layer = 1, .tile = 0};
    IrisSlide::TileGetInfo got;
    REQUIRE(IrisSlide::get_tile(desc, got).succeeded());
    REQUIRE_FALSE(got.resident);
    Iris::Result landed = Iris::Result::success();
    REQUIRE(fetch_once(slide, remote, landed));
    INFO(landed.message);
    CHECK(landed.succeeded());
    REQUIRE(IrisSlide::get_tile(desc, got).succeeded());
    CHECK(got.resident);
}

TEST_CASE("A remote slide given no request size sizes it from the link: where the round trip outlasts the transfers, its requests grow",
          "[Phantom_04]")
{
    const encoder_test::ScratchFolder folder("phantom");
    const Remote remote = remote_of(write_wide_slide(folder.path));
    std::vector<Iris::File::Size> sizes;
    std::vector<Iris::Result> landed;
    const auto slow = [&remote, &sizes, &landed](FetchRequest&& request) noexcept {
        std::this_thread::sleep_for(ROUND_TRIP);
        write_range(remote, request);
        if (request.tiles > 0) sizes.push_back(request.range.size);
        landed.push_back(request.complete(Iris::Result::success()));
    };
    IrisSlide::Slide slide;
    REQUIRE(IrisSlide::open_remote_slide({}, slow, slide).succeeded());
    REQUIRE(slide);
    // One tile at a time, in file order: each read finds the next tile not resident, and its request
    // takes the free tiles after it up to the request's least.
    for (Iris::TileIndex global = 0; global < WIDE_TILES; ++global) {
        const auto [layer, tile] = place_of(WIDE_LAYERS, global);
        IrisSlide::TileGetInfo got;
        REQUIRE(IrisSlide::get_tile({.slide = slide, .layer = layer, .tile = tile}, got).succeeded());
        if (got.resident) continue;
        bool requested = false;
        REQUIRE(IrisSlide::fetch_tiles(slide, slow, requested).succeeded());
        REQUIRE(requested);
    }
    for (const Iris::Result& result : landed) {
        INFO(result.message);
        CHECK(result.succeeded());
    }
    INFO("request sizes: " << Catch::Detail::stringify(sizes));
    REQUIRE(sizes.size() >= 3);
    // Each request took about one round trip, so the next spans about twice its bytes: the largest
    // spans at least four times the first, where a fixed request size spans the same each time.
    CHECK(*std::ranges::max_element(sizes) >= 4 * sizes.front());
}

TEST_CASE("A slide hands out one request a run of wanted tiles, every run before any lands", "[Phantom_04]")
{
    const encoder_test::ScratchFolder folder("phantom");
    const Remote remote = remote_of(write_wide_slide(folder.path));
    const IrisSlide::Slide slide = open_described(remote, {}).slide;
    // write_wide_slide writes its tiles in index order, WIDE_TILE bytes each, so the finest layer's tiles
    // follow one another in the file, a few bytes of block framing between them. The opening moves under 32 KiB, and the highest rate times the
    // shortest time is at most the largest request's bytes, so the least is LINK_REQUEST_FLOOR (64 KiB,
    // two tiles) and the most four times that, whatever the timing: a request padded to its least would
    // carry two runs and the free tile between them.
    constexpr std::uint32_t FINEST = 1;
    constexpr std::array<std::array<std::uint32_t, 2>, 4> RUNS {{{0, 1}, {3, 4}, {6, 7}, {9, 10}}};
    for (const auto& run : RUNS) {
        for (const std::uint32_t tile : run) {
            IrisSlide::TileGetInfo got;
            REQUIRE(IrisSlide::get_tile({.slide = slide, .layer = FINEST, .tile = tile}, got).succeeded());
            REQUIRE_FALSE(got.resident);   // queued for the fetch
        }
    }
    std::vector<FetchRequest> held;
    bool requested = true;
    while (requested) {
        REQUIRE(held.size() <= RUNS.size());   // a slide that hands out more than one request a run fails here
        const Iris::Result taken = IrisSlide::fetch_tiles(
            slide, [&held](FetchRequest&& request) noexcept { held.push_back(std::move(request)); }, requested);
        INFO(taken.message);
        REQUIRE(taken.succeeded());
    }
    std::vector<std::uint32_t> carried;
    for (const FetchRequest& request : held) carried.push_back(request.tiles);
    INFO("tiles a request: " << Catch::Detail::stringify(carried));
    REQUIRE(held.size() == RUNS.size());
    for (FetchRequest& request : held) {
        CHECK(request.tiles == 2);
        CHECK(request.range.size < 3 * WIDE_TILE);   // its run's two tiles, short of the free tile's bytes
        write_range(remote, request);
        const Iris::Result done = request.complete(Iris::Result::success());
        INFO(done.message);
        CHECK(done.succeeded());
    }
    // The free tiles between the runs were not fetched.
    for (const std::uint32_t tile : {2U, 5U, 8U}) {
        IrisSlide::TileGetInfo got;
        REQUIRE(IrisSlide::get_tile({.slide = slide, .layer = FINEST, .tile = tile}, got).succeeded());
        CHECK_FALSE(got.resident);
    }
}

TEST_CASE("A request's tiles arrive as the network function receives them, each readable once its bytes are all in, before the completion",
          "[Phantom_05][Phantom_09]")
{
    const encoder_test::ScratchFolder folder("phantom");
    const std::filesystem::path path = write_wide_slide(folder.path);
    const Remote remote = remote_of(path);
    const Opened opened = open_described(remote, {.request_size = WHOLE_RUN});
    queue_tiles(opened.slide, WIDE_FINEST, WIDE_RUN);
    FetchRequest held = hold_next(opened.slide);
    REQUIRE(held.tiles == WIDE_RUN.size());
    write_range(remote, held);
    const Iris::File::Size first_end = through_wide(remote, held.range, WIDE_FINEST_FIRST);
    const Iris::File::Size second_end = through_wide(remote, held.range, WIDE_FINEST_FIRST + 1);

    // One byte short of the first tile's end lands nothing; its end lands it alone.
    CHECK(held.complete.on_received(first_end - 1).succeeded());
    CHECK_FALSE(is_resident(opened.slide, WIDE_FINEST, 0));
    CHECK(held.complete.on_received(first_end).succeeded());
    CHECK(is_resident(opened.slide, WIDE_FINEST, 0));
    CHECK_FALSE(is_resident(opened.slide, WIDE_FINEST, 1));
    CHECK(held.complete.on_received(second_end).succeeded());
    CHECK(is_resident(opened.slide, WIDE_FINEST, 1));
    CHECK_FALSE(is_resident(opened.slide, WIDE_FINEST, 2));
    const Iris::Result done = held.complete(Iris::Result::success());
    INFO(done.message);
    CHECK(done.succeeded());
    const IrisSlide::Slide local = open_local(path);
    for (const std::uint32_t tile : WIDE_RUN) {
        IrisSlide::TileGetInfo got, expected;
        REQUIRE(IrisSlide::get_tile({.slide = opened.slide, .layer = WIDE_FINEST, .tile = tile}, got).succeeded());
        REQUIRE(IrisSlide::get_tile({.slide = local, .layer = WIDE_FINEST, .tile = tile}, expected).succeeded());
        CHECK(got.resident);
        CHECK(same_bytes(got.stream, expected.stream));
    }
}

TEST_CASE("Every byte said received lands every tile before the completion, which lands none twice", "[Phantom_05][Phantom_09]")
{
    const encoder_test::ScratchFolder folder("phantom");
    const Remote remote = remote_of(write_wide_slide(folder.path));
    const Opened opened = open_described(remote, {.request_size = WHOLE_RUN, .keep_retrieved_tile_indices = true});
    queue_tiles(opened.slide, WIDE_FINEST, WIDE_RUN);
    FetchRequest held = hold_next(opened.slide);
    write_range(remote, held);
    CHECK(held.complete.on_received(held.range.size).succeeded());
    for (const std::uint32_t tile : WIDE_RUN) CHECK(is_resident(opened.slide, WIDE_FINEST, tile));
    CHECK(held.complete(Iris::Result::success()).succeeded());
    std::vector<IrisSlide::RemoteTile> drained;
    REQUIRE(IrisSlide::drain_on_received_callbacks(opened.slide, [&drained](std::span<const IrisSlide::RemoteTile> tiles) noexcept {
                drained.insert(drained.end(), tiles.begin(), tiles.end());
            }).succeeded());
    CHECK(drained == std::vector<IrisSlide::RemoteTile> {{WIDE_FINEST, 0}, {WIDE_FINEST, 1}, {WIDE_FINEST, 2}});
    CHECK(drain(opened.slide, remote) == 0);   // nothing left wanted
}

TEST_CASE("A read failing after some tiles were received keeps them and asks again for the rest alone", "[Phantom_05][Phantom_09]")
{
    const encoder_test::ScratchFolder folder("phantom");
    const std::filesystem::path path = write_wide_slide(folder.path);
    const Remote remote = remote_of(path);
    const Opened opened = open_described(remote, {.request_size = WHOLE_RUN});
    queue_tiles(opened.slide, WIDE_FINEST, WIDE_RUN);
    FetchRequest held = hold_next(opened.slide);
    write_range(remote, held);
    CHECK(held.complete.on_received(through_wide(remote, held.range, WIDE_FINEST_FIRST)).succeeded());
    const Iris::Result broken = Iris::Result::failure(Iris::Domain::IRIS_SLIDE, IrisSlide::SlideError::REMOTE_FETCH_FAILED,
                                                      "the test's network function lost its connection mid-reply");
    CHECK(held.complete(broken).message == broken.message);

    // The tile received before the failure stays, with the file's bytes; the rest are asked for again.
    const IrisSlide::Slide local = open_local(path);   // its stream is a view of the local slide, kept while compared
    IrisSlide::TileGetInfo got, expected;
    REQUIRE(IrisSlide::get_tile({.slide = opened.slide, .layer = WIDE_FINEST, .tile = 0}, got).succeeded());
    REQUIRE(IrisSlide::get_tile({.slide = local, .layer = WIDE_FINEST, .tile = 0}, expected).succeeded());
    CHECK(got.resident);
    CHECK(same_bytes(got.stream, expected.stream));
    CHECK_FALSE(is_resident(opened.slide, WIDE_FINEST, 1));
    FetchRequest again = hold_next(opened.slide);
    CHECK(again.tiles == WIDE_RUN.size() - 1);
    CHECK(again.range.offset > held.range.offset);
    write_range(remote, again);
    CHECK(again.complete(Iris::Result::success()).succeeded());
    for (const std::uint32_t tile : WIDE_RUN) CHECK(is_resident(opened.slide, WIDE_FINEST, tile));
}

TEST_CASE("A failed request's tiles not landed are asked for again into the bytes it reserved, so it needs no more room",
          "[Phantom_05][Phantom_09]")
{
    const encoder_test::ScratchFolder folder("phantom");
    const std::filesystem::path path = write_wide_slide(folder.path);
    const Remote remote = remote_of(path);
    // Room for the one request alone: a retry that claimed new room would be refused for want of it.
    const Opened opened = open_described(remote, {.request_size = WHOLE_RUN, .capacity = WIDE_RUN.size() * WIDE_TILE + 1024});
    queue_tiles(opened.slide, WIDE_FINEST, WIDE_RUN);
    FetchRequest held = hold_next(opened.slide);
    REQUIRE(held.tiles == WIDE_RUN.size());
    write_range(remote, held);
    CHECK(held.complete.on_received(through_wide(remote, held.range, WIDE_FINEST_FIRST)).succeeded());
    const std::byte* reserved = held.destination.data();
    const ByteRange first = held.range;
    const Iris::Result broken = Iris::Result::failure(Iris::Domain::IRIS_SLIDE, IrisSlide::SlideError::REMOTE_FETCH_FAILED,
                                                      "the test's network function lost its connection mid-reply");
    CHECK(held.complete(broken).message == broken.message);

    FetchRequest again = hold_next(opened.slide);
    CHECK(again.tiles == WIDE_RUN.size() - 1);
    CHECK(again.range.offset > first.offset);
    CHECK(again.range.offset + again.range.size == first.offset + first.size);
    // The same bytes of the arena, past the tile that landed.
    CHECK(again.destination.data() == reserved + (again.range.offset - first.offset));
    write_range(remote, again);
    CHECK(again.complete(Iris::Result::success()).succeeded());
    for (const std::uint32_t tile : WIDE_RUN) CHECK(is_resident(opened.slide, WIDE_FINEST, tile));

    // A completion dropped uncalled is asked for again into its bytes too, in a phantom as tight.
    const Opened tight = open_described(remote, {.request_size = WHOLE_RUN, .capacity = WIDE_RUN.size() * WIDE_TILE + 1024});
    queue_tiles(tight.slide, WIDE_FINEST, WIDE_RUN);
    std::span<std::byte> dropped_into;
    { const FetchRequest dropped = hold_next(tight.slide); dropped_into = dropped.destination; }
    FetchRequest retried = hold_next(tight.slide);
    CHECK(retried.destination.data() == dropped_into.data());
    CHECK(retried.destination.size() == dropped_into.size());
    write_range(remote, retried);
    CHECK(retried.complete(Iris::Result::success()).succeeded());
    for (const std::uint32_t tile : WIDE_RUN) CHECK(is_resident(tight.slide, WIDE_FINEST, tile));
}

TEST_CASE("A Z-stacked tile whose frame is refused as it is received is refused naming it, and alone is asked for again",
          "[Phantom_05][Phantom_09]")
{
    const encoder_test::ScratchFolder folder("phantom");
    const std::filesystem::path path = write_stack_slide(folder.path);
    const Remote remote = remote_of(path);
    const Opened opened = open_described(remote, {.request_size = WHOLE_RUN});
    constexpr std::array<std::uint32_t, STACK_TILES> ALL {0, 1, 2, 3};
    queue_tiles(opened.slide, 0, ALL);
    FetchRequest held = hold_next(opened.slide);
    REQUIRE(held.tiles == STACK_TILES);
    write_range(remote, held);
    // Every tile is the same stream, written in tile order, each after its tile frame: the second tile's
    // frame is zeroed, so IFE's check refuses it.
    const tile_streams::Stream stream = tile_streams::stack_av1();
    const auto* bytes = reinterpret_cast<const std::byte*>(stream.data());
    const std::span<std::byte> landed = held.destination;
    const auto first = std::search(landed.begin(), landed.end(), bytes, bytes + stream.size());
    REQUIRE(first != landed.end());
    const auto second = std::search(first + 1, landed.end(), bytes, bytes + stream.size());
    REQUIRE(second != landed.end());
    std::fill(second - static_cast<std::ptrdiff_t>(Iris::File::blocks::TILE_PIXEL_DATA::header_size), second, std::byte {0});
    const auto first_end = static_cast<Iris::File::Size>(first - landed.begin()) + stream.size();
    const auto second_end = static_cast<Iris::File::Size>(second - landed.begin()) + stream.size();

    CHECK(held.complete.on_received(first_end).succeeded());
    CHECK(is_resident(opened.slide, 0, 0));
    const Iris::Result refused = held.complete.on_received(second_end);
    INFO(refused.message);
    CHECK(refused.failed());
    CHECK(is_ife(refused, FileError::BAD_TILE_ENTRY));
    CHECK_THAT(refused.message, ContainsSubstring("tile 1") && ContainsSubstring("tile frame"));
    CHECK(is_resident(opened.slide, 0, 0));
    for (const std::uint32_t tile : {1U, 2U, 3U}) CHECK_FALSE(is_resident(opened.slide, 0, tile));
    // Each frame is checked on its own, as the completion has always checked them: the tiles after the
    // refused one land when their frames pass, and the refused one alone is asked for again.
    const Iris::Result done = held.complete(Iris::Result::success());
    INFO(done.message);
    CHECK(done.succeeded());
    CHECK_FALSE(is_resident(opened.slide, 0, 1));
    for (const std::uint32_t tile : {2U, 3U}) CHECK(is_resident(opened.slide, 0, tile));
    CHECK(drain(opened.slide, remote) == 1);
    for (const std::uint32_t tile : ALL) CHECK(is_resident(opened.slide, 0, tile));
}

TEST_CASE("Bytes received below an earlier count, or past the request's size, are refused naming both", "[Phantom_09]")
{
    const encoder_test::ScratchFolder folder("phantom");
    const Remote remote = remote_of(write_wide_slide(folder.path));
    const Opened opened = open_described(remote, {.request_size = WHOLE_RUN});
    queue_tiles(opened.slide, WIDE_FINEST, WIDE_RUN);
    FetchRequest held = hold_next(opened.slide);
    write_range(remote, held);
    const Iris::File::Size first_end = through_wide(remote, held.range, WIDE_FINEST_FIRST);
    CHECK(held.complete.on_received(first_end).succeeded());
    const Iris::Result back = held.complete.on_received(first_end - 1);
    CHECK(back.failed());
    CHECK(back.code == static_cast<std::uint32_t>(IrisSlide::SlideError::REMOTE_FETCH_FAILED));
    CHECK_THAT(back.message, ContainsSubstring(std::to_string(first_end - 1)) && ContainsSubstring(std::to_string(first_end)));
    const Iris::Result past = held.complete.on_received(held.range.size + 1);
    CHECK(past.failed());
    CHECK_THAT(past.message, ContainsSubstring(std::to_string(held.range.size + 1)) &&
                             ContainsSubstring(std::to_string(held.range.size)));
    // The request goes on: refused counts change nothing.
    CHECK(held.complete(Iris::Result::success()).succeeded());
    for (const std::uint32_t tile : WIDE_RUN) CHECK(is_resident(opened.slide, WIDE_FINEST, tile));
}

TEST_CASE("The opening's requests accept bytes received and complete whole; a completed request refuses them; a local slide fetches and drains nothing",
          "[Phantom_09]")
{
    const encoder_test::ScratchFolder folder("phantom");
    const std::filesystem::path path = write_wide_slide(folder.path);
    const Remote remote = remote_of(path);
    // Each opening request is said received in two pieces before its completion, and again after it.
    std::vector<Iris::Result> pieces, late;
    const auto in_pieces = [&remote, &pieces, &late](FetchRequest&& request) noexcept {
        write_range(remote, request);
        pieces.push_back(request.complete.on_received(request.range.size / 2));
        pieces.push_back(request.complete.on_received(request.range.size));
        static_cast<void>(request.complete(Iris::Result::success()));
        late.push_back(request.complete.on_received(request.range.size));
    };
    IrisSlide::Slide slide;
    const Iris::Result opened = IrisSlide::open_remote_slide(
        {.request_size = WHOLE_RUN, .keep_retrieved_tile_indices = true}, in_pieces, slide);
    INFO(opened.message);
    REQUIRE(opened.succeeded());
    REQUIRE(slide);
    REQUIRE(pieces.size() == 2 * OPENING_REQUESTS);
    for (const Iris::Result& piece : pieces) CHECK(piece.succeeded());
    REQUIRE(late.size() == OPENING_REQUESTS);
    for (const Iris::Result& after : late) {
        CHECK(after.failed());
        CHECK(after.code == static_cast<std::uint32_t>(IrisSlide::SlideError::REMOTE_FETCH_FAILED));
        CHECK_THAT(after.message, ContainsSubstring("already completed"));
    }
    // The opening makes no tile readable, so there is nothing to drain.
    bool called = false;
    const auto note = [&called](std::span<const IrisSlide::RemoteTile>) noexcept { called = true; };
    REQUIRE(IrisSlide::drain_on_received_callbacks(slide, note).succeeded());
    CHECK_FALSE(called);
    // A slide opened from a local file has nothing to fetch or drain; no slide is refused.
    const IrisSlide::Slide local = open_local(path);
    bool requested = true;
    bool asked = false;
    CHECK(IrisSlide::fetch_tiles(local, [&asked](FetchRequest&&) noexcept { asked = true; }, requested).succeeded());
    CHECK_FALSE(requested);
    CHECK_FALSE(asked);
    CHECK(IrisSlide::drain_on_received_callbacks(local, note).succeeded());
    const Iris::Result none = IrisSlide::drain_on_received_callbacks(IrisSlide::Slide {}, note);
    CHECK(none.failed());
    CHECK(none.code == static_cast<std::uint32_t>(IrisSlide::SlideError::REMOTE_FETCH_FAILED));
    const Iris::Result nothing = IrisSlide::fetch_tiles(IrisSlide::Slide {}, [&asked](FetchRequest&&) noexcept { asked = true; }, requested);
    CHECK(nothing.failed());
    CHECK_FALSE(requested);
    CHECK_FALSE(asked);
    CHECK_FALSE(called);
}
TEST_CASE("Tiles received are drained on the caller's thread, each once, every tile landed since the last drain in one array",
          "[Phantom_09]")
{
    const encoder_test::ScratchFolder folder("phantom");
    const Remote remote = remote_of(write_wide_slide(folder.path));
    const Opened opened = open_described(remote, {.request_size = WHOLE_RUN, .keep_retrieved_tile_indices = true});
    const std::thread::id caller = std::this_thread::get_id();
    std::vector<std::vector<IrisSlide::RemoteTile>> drained;
    bool off_the_caller = false;
    const auto drain_now = [&opened, &drained, &off_the_caller, caller] {
        const Iris::Result taken = IrisSlide::drain_on_received_callbacks(
            opened.slide, [&drained, &off_the_caller, caller](std::span<const IrisSlide::RemoteTile> tiles) noexcept {
                off_the_caller = off_the_caller || std::this_thread::get_id() != caller;
                drained.emplace_back(tiles.begin(), tiles.end());
            });
        REQUIRE(taken.succeeded());
    };

    // Received in pieces on the network function's own thread: one array a piece that landed a tile.
    queue_tiles(opened.slide, WIDE_FINEST, WIDE_RUN);
    FetchRequest held = hold_next(opened.slide);
    write_range(remote, held);
    for (const Iris::TileIndex global : {WIDE_FINEST_FIRST, WIDE_FINEST_FIRST + 1}) {
        Iris::Result received = Iris::Result::success();
        const Iris::File::Size through = through_wide(remote, held.range, global);
        std::thread([&held, &received, through] { received = held.complete.on_received(through); }).join();
        CHECK(received.succeeded());
        drain_now();
    }
    std::thread([&held] { static_cast<void>(held.complete(Iris::Result::success())); }).join();
    drain_now();
    drain_now();   // nothing landed since: no call
    using Tiles = std::vector<IrisSlide::RemoteTile>;
    CHECK(drained == std::vector<Tiles> {{{WIDE_FINEST, 0}}, {{WIDE_FINEST, 1}}, {{WIDE_FINEST, 2}}});
    CHECK_FALSE(off_the_caller);

    // A reply read whole and completed: one array with every tile.
    drained.clear();
    constexpr std::array<std::uint32_t, 2> NEXT {3, 4};
    queue_tiles(opened.slide, WIDE_FINEST, NEXT);
    FetchRequest whole = hold_next(opened.slide);
    write_range(remote, whole);
    CHECK(whole.complete(Iris::Result::success()).succeeded());
    drain_now();
    CHECK(drained == std::vector<Tiles> {{{WIDE_FINEST, 3}, {WIDE_FINEST, 4}}});

    // A phantom that was not asked to keep them keeps none.
    const Opened quiet = open_described(remote, {.request_size = WHOLE_RUN});
    queue_tiles(quiet.slide, WIDE_FINEST, WIDE_RUN);
    CHECK(drain(quiet.slide, remote) == 1);
    bool called = false;
    REQUIRE(IrisSlide::drain_on_received_callbacks(quiet.slide, [&called](std::span<const IrisSlide::RemoteTile>) noexcept {
                called = true;
            }).succeeded());
    CHECK_FALSE(called);
}

namespace {
using Tiles = std::vector<IrisSlide::RemoteTile>;
/// want_tiles of @p wanted on @p slide; the tiles it let go, in the order it gave them.
Tiles want(const IrisSlide::Slide& slide, const Tiles& wanted)
{
    Tiles released;
    const Iris::Result result = IrisSlide::want_tiles(slide, wanted, [&released](std::span<const IrisSlide::RemoteTile> tiles) noexcept {
        released.insert(released.end(), tiles.begin(), tiles.end());
    });
    INFO(result.message);
    REQUIRE(result.succeeded());
    return released;
}
/// fetch_tiles until nothing is requested, every request arriving; the tiles every request carried, and each
/// range asked for in @p asked.
std::uint32_t fetch_all(const IrisSlide::Slide& slide, const Remote& remote, std::vector<ByteRange>& asked)
{
    std::uint32_t carried = 0;
    bool requested = true;
    while (requested) {
        REQUIRE(asked.size() <= WIDE_TILES);   // a slide that asks forever fails here
        const Iris::Result taken = IrisSlide::fetch_tiles(
            slide, [&remote, &asked, &carried](FetchRequest&& request) noexcept {
                carried += request.tiles;
                serving(remote, asked)(std::move(request));
            }, requested);
        INFO(taken.message);
        REQUIRE(taken.succeeded());
    }
    return carried;
}
std::uint32_t fetch_all(const IrisSlide::Slide& slide, const Remote& remote)
{
    std::vector<ByteRange> asked;
    return fetch_all(slide, remote, asked);
}
/// Whether any range of @p asked carries wide tile @p global's stream: write_wide_slide fills each tile's
/// WIDE_TILE bytes with its global index. Checked from the ranges, since a read of the tile would want it.
bool asks_for(const Remote& remote, const std::vector<ByteRange>& asked, Iris::TileIndex global)
{
    return std::ranges::any_of(asked, [&remote, global](const ByteRange& range) {
        const auto first = remote.begin() + static_cast<std::ptrdiff_t>(range.offset);
        const auto last = first + static_cast<std::ptrdiff_t>(range.size);
        return std::search_n(first, last, WIDE_TILE, static_cast<std::byte>(global)) != last;
    });
}
} // namespace

TEST_CASE("A pan lets go of the queued tiles that left the view, before they are fetched, and reports them", "[Phantom_10]")
{
    const encoder_test::ScratchFolder folder("phantom");
    const Remote remote = remote_of(write_wide_slide(folder.path));
    const IrisSlide::Slide slide = open_described(remote, {.request_size = WHOLE_RUN}).slide;
    // The first view's tiles are read, and queued, but not fetched before the view pans away.
    queue_tiles(slide, WIDE_FINEST, WIDE_RUN);
    const Tiles panned {{WIDE_FINEST, 20}, {WIDE_FINEST, 21}};
    CHECK(want(slide, panned).empty());   // nothing let go yet: no fetch has reached the queue
    // Tile 2 is read again after the pan, so it is still wanted.
    REQUIRE_FALSE(is_resident(slide, WIDE_FINEST, 2));
    // The fetch asks for tile 2 and the new view's tiles, which no read queued, and nothing of tiles 0 and 1.
    std::vector<ByteRange> asked;
    CHECK(fetch_all(slide, remote, asked) == 3);
    for (const std::uint32_t tile : {0U, 1U}) CHECK_FALSE(asks_for(remote, asked, WIDE_FINEST_FIRST + tile));
    for (const std::uint32_t tile : {2U, 20U, 21U}) CHECK(is_resident(slide, WIDE_FINEST, tile));
    // The next call reports the tiles let go, once, in the order they were.
    CHECK(want(slide, panned) == Tiles {{WIDE_FINEST, 0}, {WIDE_FINEST, 1}});
    CHECK(want(slide, panned).empty());
    // A tile let go is queued again by its next read.
    REQUIRE_FALSE(is_resident(slide, WIDE_FINEST, 0));
    CHECK(fetch_all(slide, remote) == 1);
    CHECK(is_resident(slide, WIDE_FINEST, 0));
    CHECK(want(slide, panned).empty());
}

TEST_CASE("A run planned around a tile still wanted stops at a queued tile that left the view", "[Phantom_10]")
{
    const encoder_test::ScratchFolder folder("phantom");
    const Remote remote = remote_of(write_wide_slide(folder.path));
    const IrisSlide::Slide slide = open_described(remote, {.request_size = WHOLE_RUN}).slide;
    // Tile 2 queued before tile 1, its neighbor in the file, so tile 2 is planned while tile 1 is still queued.
    constexpr std::array<std::uint32_t, 2> READ {2, 1};
    queue_tiles(slide, WIDE_FINEST, READ);
    const Tiles kept {{WIDE_FINEST, 2}};
    CHECK(want(slide, kept).empty());
    std::vector<ByteRange> asked;
    CHECK(fetch_all(slide, remote, asked) == 1);   // tile 2 alone: the run stops at tile 1, which left the view
    CHECK_FALSE(asks_for(remote, asked, WIDE_FINEST_FIRST + 1));
    CHECK(want(slide, kept) == Tiles {{WIDE_FINEST, 1}});
}

TEST_CASE("A queued tile that left the view and is named again before a fetch is fetched once and not let go", "[Phantom_10]")
{
    const encoder_test::ScratchFolder folder("phantom");
    const Remote remote = remote_of(write_wide_slide(folder.path));
    const IrisSlide::Slide slide = open_described(remote, {.request_size = WHOLE_RUN}).slide;
    constexpr std::array<std::uint32_t, 2> READ {0, 1};
    queue_tiles(slide, WIDE_FINEST, READ);
    CHECK(want(slide, {{WIDE_FINEST, 0}, {WIDE_FINEST, 1}}).empty());
    CHECK(want(slide, {{WIDE_FINEST, 20}}).empty());   // tiles 0 and 1 left the view, still queued
    const Tiles back {{WIDE_FINEST, 0}, {WIDE_FINEST, 20}};
    CHECK(want(slide, back).empty());                 // tile 0 came back before any fetch
    std::vector<ByteRange> asked;
    CHECK(fetch_all(slide, remote, asked) == 2);      // tiles 0 and 20, each once
    CHECK(asks_for(remote, asked, WIDE_FINEST_FIRST + 0));
    CHECK_FALSE(asks_for(remote, asked, WIDE_FINEST_FIRST + 1));
    CHECK(want(slide, back) == Tiles {{WIDE_FINEST, 1}});
    CHECK(is_resident(slide, WIDE_FINEST, 0));
    CHECK(is_resident(slide, WIDE_FINEST, 20));
}

TEST_CASE("A tile want_tiles names that the slide does not have is refused naming it, and nothing changes; a local slide wants nothing",
          "[Phantom_10]")
{
    const encoder_test::ScratchFolder folder("phantom");
    const std::filesystem::path path = write_wide_slide(folder.path);
    const Remote remote = remote_of(path);
    const IrisSlide::Slide slide = open_described(remote, {.request_size = WHOLE_RUN}).slide;
    bool called = false;
    const auto note = [&called](std::span<const IrisSlide::RemoteTile>) noexcept { called = true; };
    const Tiles past_layer {{WIDE_FINEST, 3}, {static_cast<std::uint32_t>(WIDE_LAYERS.size()), 0}};
    const Iris::Result no_layer = IrisSlide::want_tiles(slide, past_layer, note);
    CHECK(no_layer.domain == Iris::Domain::IRIS_SLIDE);
    CHECK(no_layer.code == static_cast<std::uint32_t>(IrisSlide::SlideError::REMOTE_FETCH_FAILED));
    CHECK_THAT(no_layer.message, ContainsSubstring("layer 2"));
    const Tiles past_tile {{WIDE_FINEST, 64}};
    const Iris::Result no_tile = IrisSlide::want_tiles(slide, past_tile, note);
    CHECK(no_tile.code == static_cast<std::uint32_t>(IrisSlide::SlideError::REMOTE_FETCH_FAILED));
    CHECK_THAT(no_tile.message, ContainsSubstring("tile 64"));
    CHECK(fetch_all(slide, remote) == 0);   // tile 3, named beside the refused tile, was not queued
    CHECK_FALSE(called);
    const Tiles view {{WIDE_FINEST, 3}};
    CHECK(IrisSlide::want_tiles(open_local(path), view, note).succeeded());
    CHECK_FALSE(called);
}

TEST_CASE("A view panning while threads fetch and land leaves its last view resident, and every tile not resident reported let go",
          "[Phantom_07][Phantom_10]")
{
    const encoder_test::ScratchFolder folder("phantom");
    const Remote remote = remote_of(write_wide_slide(folder.path));
    const IrisSlide::Slide slide = open_described(remote, {.request_size = WHOLE_RUN}).slide;
    constexpr std::uint32_t FINEST_TILES = 8 * 8, VIEW = 6, PANS = 200;
    std::atomic<std::uint32_t> failed {0};
    std::atomic<bool> panned {false};
    const auto fetch = [&slide, &remote, &failed, &panned]() {
        while (!panned.load()) {
            bool requested = false;
            const Iris::Result taken = IrisSlide::fetch_tiles(
                slide, [&remote, &failed](FetchRequest&& request) noexcept {
                    const std::size_t half = request.range.size / 2;
                    write_part(remote, request, 0, half);
                    if (request.complete.on_received(half).failed()) ++failed;
                    write_part(remote, request, half, request.range.size);
                    if (request.complete(Iris::Result::success()).failed()) ++failed;
                }, requested);
            if (taken.failed()) ++failed;
            if (!requested) std::this_thread::yield();
        }
    };
    std::vector<std::thread> fetchers;
    for (std::size_t fetcher = 0; fetcher < FETCHERS; ++fetcher) fetchers.emplace_back(fetch);
    // The view slides along the finest layer and back, on this thread, as a caller's frames do.
    std::vector<bool> released(FINEST_TILES, false);
    Tiles view;
    for (std::uint32_t pan = 0; pan < PANS; ++pan) {
        const std::uint32_t first = pan % (2 * (FINEST_TILES - VIEW));
        const std::uint32_t at = first < FINEST_TILES - VIEW ? first : 2 * (FINEST_TILES - VIEW) - first;
        view.clear();
        for (std::uint32_t tile = at; tile < at + VIEW; ++tile) view.push_back({WIDE_FINEST, tile});
        for (const IrisSlide::RemoteTile& let_go : want(slide, view)) released[let_go.tile] = true;
    }
    panned = true;
    for (std::thread& thread : fetchers) thread.join();
    CHECK(failed.load() == 0);
    // What the fetchers had not reached is fetched now, and the last tiles let go are reported.
    static_cast<void>(fetch_all(slide, remote));
    for (const IrisSlide::RemoteTile& let_go : want(slide, view)) released[let_go.tile] = true;
    for (const IrisSlide::RemoteTile& tile : view) CHECK(is_resident(slide, WIDE_FINEST, tile.tile));
    for (std::uint32_t tile = 0; tile < FINEST_TILES; ++tile) {
        INFO("tile " << tile);
        CHECK((released[tile] || is_resident(slide, WIDE_FINEST, tile)));
    }
}

TEST_CASE("A remote slide's messages name its source only up to its query or fragment", "[Phantom_11]")
{
    // A signed URL's token and a case identifier, which no message may show.
    const std::string shown = "https://host/slide.iris";
    // A credential in the URL's userinfo, which no message may show either (VisibleFirstFixes_43.7).
    const std::string source = "https://reader:pass-91c2@host/slide.iris?X-Amz-Signature=secret-7f3a#case-1234";
    // A password holding an @: the userinfo runs to the authority's last @.
    CHECK(IrisSlide::shown_source("https://reader:p@ss-91c2@host/slide.iris?x") == shown);
    const auto check_message = [&shown](const Iris::Result& result) {
        INFO(result.message);
        CHECK(result.failed());
        CHECK_THAT(result.message, ContainsSubstring(shown));
        CHECK_THAT(result.message, !ContainsSubstring("secret-7f3a"));
        CHECK_THAT(result.message, !ContainsSubstring("case-1234"));
        CHECK_THAT(result.message, !ContainsSubstring("pass-91c2"));
        CHECK_THAT(result.message, !ContainsSubstring("reader"));
    };
    // Refused before any request: a request size whose least passes its most.
    IrisSlide::Slide never;
    std::vector<ByteRange> asked;
    const Remote none;
    check_message(open_serving(none, {.source = source, .request_size = IrisSlide::RequestBytes {.least = 2, .most = 1}}, asked, never));
    // Refused by the header's check: bytes that are not an Iris file.
    const Remote not_iris(std::size_t {1} << 12, std::byte {0x5A});
    check_message(open_serving(not_iris, {.source = source}, asked, never));
    // Refused by the cache's own checks once open: a tile want_tiles names that the slide does not have.
    const encoder_test::ScratchFolder folder("phantom");
    const Remote remote = remote_of(write_wide_slide(folder.path));
    const Opened opened = open_described(remote, {.source = source, .request_size = WHOLE_RUN});
    const Tiles past {{WIDE_FINEST, 64}};
    check_message(IrisSlide::want_tiles(opened.slide, past, [](std::span<const IrisSlide::RemoteTile>) noexcept {}));
    // A count of bytes received that falls.
    queue_tiles(opened.slide, WIDE_FINEST, WIDE_RUN);
    FetchRequest held = hold_next(opened.slide);
    write_range(remote, held);
    REQUIRE(held.complete.on_received(held.range.size).succeeded());
    check_message(held.complete.on_received(1));
    static_cast<void>(held.complete(Iris::Result::success()));
}

TEST_CASE("Eight threads reading, fetching and landing at once leave every tile resident with the file's bytes",
          "[Phantom_03][Phantom_07][Phantom_09]")
{
    const encoder_test::ScratchFolder folder("phantom");
    const std::filesystem::path path = write_jpeg_slide(folder.path);
    const Remote remote = remote_of(path);
    const Opened opened = open_remote(remote);
    const IrisSlide::Slide local = open_local(path);
    std::vector<IrisSlide::TileGetInfo> expected(JPEG_TILES);
    for (Iris::TileIndex global = 0; global < JPEG_TILES; ++global) {
        const auto [layer, tile] = place_of(JPEG_LAYERS, global);
        REQUIRE(IrisSlide::get_tile({.slide = local, .layer = layer, .tile = tile}, expected[global]).succeeded());
    }
    // Worker threads count what went wrong; Catch2's assertions are made on this thread alone.
    std::atomic<std::uint32_t> requests {0}, wrong {0}, failed {0}, readers_done {0};
    const auto deadline = std::chrono::steady_clock::now() + PATIENCE;
    // Each reader copies the Slide once: a copy per read would synchronize the readers with the fetch
    // threads through the shared pointer's count, and hide a landing that publishes its bytes too weakly.
    const auto read = [&opened, &expected, &wrong, &failed, &readers_done, deadline]() {
        IrisSlide::TileReadDesc desc {.slide = opened.slide};
        std::uint32_t resident = 0;
        while (resident < JPEG_TILES && std::chrono::steady_clock::now() < deadline) {
            resident = 0;
            for (Iris::TileIndex global = 0; global < JPEG_TILES; ++global) {
                std::tie(desc.layer, desc.tile) = place_of(JPEG_LAYERS, global);
                IrisSlide::TileGetInfo got;
                const Iris::Result read = IrisSlide::get_tile(desc, got);
                if (read.failed()) ++failed;
                if (!got.resident) continue;
                ++resident;
                if (!same_bytes(got.stream, expected[global].stream)) ++wrong;
            }
        }
        ++readers_done;
    };
    const auto fetch = [&opened, &remote, &requests, &failed, &readers_done]() {
        while (readers_done.load() < READERS) {
            bool requested = false;
            const Iris::Result taken = IrisSlide::fetch_tiles(
                opened.slide,
                [&remote, &failed](FetchRequest&& request) noexcept {
                    // Received in two pieces, each said as it lands, so readers race tiles landing
                    // before the completion as well as in it.
                    const std::size_t half = request.range.size / 2;
                    write_part(remote, request, 0, half);
                    const Iris::Result received = request.complete.on_received(half);
                    if (received.failed()) ++failed;
                    write_part(remote, request, half, request.range.size);
                    const Iris::Result landed = request.complete(Iris::Result::success());
                    if (landed.failed()) ++failed;
                },
                requested);
            if (taken.failed()) ++failed;
            if (requested) ++requests;
            else std::this_thread::yield();
        }
    };
    std::vector<std::thread> threads;
    for (std::size_t reader = 0; reader < READERS; ++reader) threads.emplace_back(read);
    for (std::size_t fetcher = 0; fetcher < FETCHERS; ++fetcher) threads.emplace_back(fetch);
    for (std::thread& thread : threads) thread.join();
    CHECK(failed.load() == 0);
    CHECK(wrong.load() == 0);
    CHECK(requests.load() > 0);
    CHECK(requests.load() < JPEG_TILES - 1);
    for (Iris::TileIndex global = 0; global < JPEG_TILES; ++global) {
        const auto [layer, tile] = place_of(JPEG_LAYERS, global);
        IrisSlide::TileGetInfo got;
        REQUIRE(IrisSlide::get_tile({.slide = opened.slide, .layer = layer, .tile = tile}, got).succeeded());
        INFO("tile " << global);
        CHECK(got.resident);
    }
}
