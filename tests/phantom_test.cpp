// RTM Phantom_01, Phantom_03, Phantom_04, Phantom_05, Phantom_06, Phantom_07
// PhantomSlide_20 (ARCHITECTURE D13): a remote slide read through its phantom. The slides are written
// through IFE's Builder in the test and served from a copy of their bytes by a transport in the test,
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
#include "IrisSlidePhantom.hpp"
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
/// The round trip a test's transport waits before each reply, standing in for a link whose round trip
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

/// One fetch_missing whose transport writes the range and completes at once, into @p landed.
bool fetch_once(const IrisSlide::Phantom& phantom, const Remote& remote, Iris::Result& landed, std::size_t shift = 0)
{
    bool requested = false;
    const Iris::Result taken = IrisSlide::fetch_missing(
        phantom,
        [&remote, &landed, shift](FetchRequest&& request) noexcept {
            write_range(remote, request, shift);
            landed = request.complete(Iris::Result::success());
        },
        requested);
    INFO(taken.message);
    REQUIRE(taken.succeeded());
    return requested;
}

/// fetch_missing until nothing is requested, every request landing; the number of requests.
std::uint32_t drain(const IrisSlide::Phantom& phantom, const Remote& remote)
{
    std::uint32_t requests = 0;
    Iris::Result landed = Iris::Result::success();
    bool requested = fetch_once(phantom, remote, landed);
    while (requested) {
        INFO(landed.message);
        REQUIRE(landed.succeeded());
        ++requests;
        REQUIRE(requests <= JPEG_TILES);   // a phantom that asks forever fails here
        requested = fetch_once(phantom, remote, landed);
    }
    return requests;
}

struct Opened {
    IrisSlide::Phantom phantom;
    IrisSlide::Slide   slide;
};
/// A phantom of @p remote, opened by its opening requests, each recorded in @p asked.
Opened open_phantom(const Remote& remote, std::vector<ByteRange>& asked)
{
    Opened opened;
    REQUIRE(IrisSlide::create_phantom({.file_size = remote.size(), .request_size = REQUEST_SIZE}, opened.phantom).succeeded());
    REQUIRE(IrisSlide::get_phantom_slide(opened.phantom, opened.slide).succeeded());
    while (!opened.slide) {
        REQUIRE(asked.size() < OPENING_REQUESTS_WITHOUT_SUMMARY);   // a phantom that asks forever fails here
        Iris::Result landed = Iris::Result::success();
        bool requested = false;
        const Iris::Result taken = IrisSlide::fetch_missing(
            opened.phantom,
            [&remote, &landed, &asked](FetchRequest&& fetch) noexcept {
                asked.push_back(fetch.range);
                write_range(remote, fetch);
                landed = fetch.complete(Iris::Result::success());
            },
            requested);
        INFO(taken.message);
        REQUIRE(taken.succeeded());
        REQUIRE(requested);
        INFO(landed.message);
        REQUIRE(landed.succeeded());
        const Iris::Result got = IrisSlide::get_phantom_slide(opened.phantom, opened.slide);
        INFO(got.message);
        REQUIRE(got.succeeded());
    }
    return opened;
}
Opened open_phantom(const Remote& remote)
{
    std::vector<ByteRange> asked;
    return open_phantom(remote, asked);
}

/// Takes the phantom's next request without completing it.
FetchRequest hold_next(const IrisSlide::Phantom& phantom)
{
    FetchRequest held;
    bool requested = false;
    const Iris::Result taken = IrisSlide::fetch_missing(
        phantom, [&held](FetchRequest&& request) noexcept { held = std::move(request); }, requested);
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
} // namespace

TEST_CASE("A phantom asks for the file header and summary, then the span of blocks the summary names, then opens",
          "[Phantom_01]")
{
    const encoder_test::ScratchFolder folder("phantom");
    const std::filesystem::path path = write_jpeg_slide(folder.path);
    const Remote remote = remote_of(path);
    std::vector<ByteRange> asked;
    const Opened opened = open_phantom(remote, asked);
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

TEST_CASE("While an opening request is in flight the phantom asks for nothing more, and has no Slide until the structure lands",
          "[Phantom_01]")
{
    const encoder_test::ScratchFolder folder("phantom");
    const Remote remote = remote_of(write_jpeg_slide(folder.path));
    IrisSlide::Phantom phantom;
    REQUIRE(IrisSlide::create_phantom({.file_size = remote.size(), .request_size = REQUEST_SIZE}, phantom).succeeded());
    IrisSlide::Slide slide;
    for (std::size_t opening = 0; opening < OPENING_REQUESTS; ++opening) {
        FetchRequest held = hold_next(phantom);
        Iris::Result unused = Iris::Result::success();
        CHECK_FALSE(fetch_once(phantom, remote, unused));
        REQUIRE(IrisSlide::get_phantom_slide(phantom, slide).succeeded());
        CHECK_FALSE(slide);
        write_range(remote, held);
        const Iris::Result landed = held.complete(Iris::Result::success());
        INFO(landed.message);
        REQUIRE(landed.succeeded());
    }
    REQUIRE(IrisSlide::get_phantom_slide(phantom, slide).succeeded());
    CHECK(slide);
}

TEST_CASE("A remote file shorter than a file header, and a request size whose least passes its most, are refused naming them",
          "[Phantom_01]")
{
    IrisSlide::Phantom phantom;
    const Iris::Result short_file = IrisSlide::create_phantom({.file_size = 10, .request_size = REQUEST_SIZE}, phantom);
    CHECK(short_file.failed());
    CHECK(short_file.code == static_cast<std::uint32_t>(IrisSlide::SlideError::REMOTE_NOT_IRIS_FILE));
    CHECK_THAT(short_file.message, ContainsSubstring("10 bytes"));
    const Iris::Result refused = IrisSlide::create_phantom({.file_size = 1 << 20, .request_size = IrisSlide::RequestBytes {.least = 9000, .most = 8000}}, phantom);
    CHECK(refused.failed());
    CHECK_THAT(refused.message, ContainsSubstring("a request size of at least 9000 and at most 8000"));
    CHECK_FALSE(phantom);
}

TEST_CASE("A slide without IFE's file summary opens in one more request, and reads as the local slide's", "[Phantom_01]")
{
    const encoder_test::ScratchFolder folder("phantom");
    const std::filesystem::path path = write_jpeg_slide(folder.path, false);
    const Remote remote = remote_of(path);
    std::vector<ByteRange> asked;
    const Opened opened = open_phantom(remote, asked);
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
    CHECK(drain(opened.phantom, remote) < JPEG_TILES - 1);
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
    IrisSlide::Phantom phantom;
    REQUIRE(IrisSlide::create_phantom({.file_size = remote.size(), .request_size = REQUEST_SIZE}, phantom).succeeded());
    Iris::Result landed = Iris::Result::success();
    REQUIRE(fetch_once(phantom, remote, landed));   // the header and summary
    CHECK(landed.failed());
    CHECK(is_ife(landed, FileError::BAD_VALIDATION));
    CHECK_THAT(landed.message, ContainsSubstring("FILE_SUMMARY"));
}

TEST_CASE("A file header whose FILE_SIZE disagrees with the store's length is refused naming both", "[Phantom_01]")
{
    const encoder_test::ScratchFolder folder("phantom");
    const Remote remote = remote_of(write_jpeg_slide(folder.path));
    constexpr std::uint64_t LONGER = 64;
    IrisSlide::Phantom phantom;
    REQUIRE(IrisSlide::create_phantom({.file_size = remote.size() + LONGER, .request_size = REQUEST_SIZE}, phantom).succeeded());
    FetchRequest header = hold_next(phantom);
    write_range(remote, header);
    const Iris::Result landed = header.complete(Iris::Result::success());
    CHECK(landed.failed());
    CHECK_THAT(landed.message, ContainsSubstring(std::to_string(remote.size())) &&
                                   ContainsSubstring(std::to_string(remote.size() + LONGER)));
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
    IrisSlide::Phantom phantom;
    REQUIRE(IrisSlide::create_phantom({.file_size = remote.size(), .request_size = REQUEST_SIZE}, phantom).succeeded());
    Iris::Result landed = Iris::Result::success();
    REQUIRE(fetch_once(phantom, remote, landed));   // the header
    REQUIRE(landed.succeeded());
    REQUIRE(fetch_once(phantom, remote, landed));   // the structure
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
    const Opened opened = open_phantom(remote);
    const IrisSlide::Slide local = open_local(path);
    // A tile not encoded is resident with nothing in it, and asks for nothing.
    const auto [null_layer, null_tile] = place_of(JPEG_LAYERS, NOT_ENCODED);
    IrisSlide::TileGetInfo got;
    REQUIRE(IrisSlide::get_tile({.slide = opened.slide, .layer = null_layer, .tile = null_tile}, got).succeeded());
    CHECK(got.resident);
    CHECK(got.z_planes == 0);
    CHECK(drain(opened.phantom, remote) == 0);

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

    CHECK(drain(opened.phantom, remote) == 1);   // the one tile wanted, in one request
    IrisSlide::TileReadInfo expected;
    Iris::Buffer local_pixels;
    REQUIRE(IrisSlide::read_tile({.slide = local, .layer = 1, .tile = 2}, local_pixels, expected).succeeded());
    const Iris::Result read = IrisSlide::read_tile(desc, pixels, info);
    INFO(read.message);
    REQUIRE(read.succeeded());
    CHECK(info == expected);
    CHECK(same_bytes(pixels, local_pixels));
}

TEST_CASE("Every tile read through a phantom decodes to the local slide's pixels, in fewer requests than tiles",
          "[Phantom_04][Phantom_05][Phantom_06]")
{
    const encoder_test::ScratchFolder folder("phantom");
    const std::filesystem::path path = write_jpeg_slide(folder.path);
    const Remote remote = remote_of(path);
    const Opened opened = open_phantom(remote);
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
        const Iris::Result taken = IrisSlide::fetch_missing(
            opened.phantom,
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
    const Opened opened = open_phantom(remote);
    constexpr std::uint32_t TILE = 1;
    const IrisSlide::TileReadDesc desc {.slide = opened.slide, .tile = TILE};
    IrisSlide::TileGetInfo got;
    REQUIRE(IrisSlide::get_tile(desc, got).succeeded());
    REQUIRE_FALSE(got.resident);
    Iris::Result landed = Iris::Result::success();
    REQUIRE(fetch_once(opened.phantom, remote, landed, 1));
    CHECK(landed.failed());
    CHECK(is_ife(landed, FileError::BAD_TILE_ENTRY));   // as IFE's lift refuses an unframed stream
    CHECK_THAT(landed.message, ContainsSubstring("tile " + std::to_string(TILE)) && ContainsSubstring("tile frame"));
    REQUIRE(IrisSlide::get_tile(desc, got).succeeded());
    CHECK_FALSE(got.resident);

    CHECK(drain(opened.phantom, remote) >= 1);   // asked for again, and landed
    const IrisSlide::Slide local = open_local(path);
    IrisSlide::TileGetInfo expected;
    REQUIRE(IrisSlide::get_tile({.slide = local, .tile = TILE}, expected).succeeded());
    REQUIRE(IrisSlide::get_tile(desc, got).succeeded());
    CHECK(got.resident);
    CHECK(got.z_planes == tile_streams::STACK);
    CHECK(same_bytes(got.stream, expected.stream));
}

TEST_CASE("A failed read, a completion dropped uncalled and a second call: the range is asked for again, the call refused",
          "[Phantom_05]")
{
    const encoder_test::ScratchFolder folder("phantom");
    const Remote remote = remote_of(write_jpeg_slide(folder.path));
    IrisSlide::Phantom phantom;
    REQUIRE(IrisSlide::create_phantom({.file_size = remote.size(), .request_size = REQUEST_SIZE}, phantom).succeeded());
    const Iris::Result broken = Iris::Result::failure(Iris::Domain::IRIS_SLIDE, IrisSlide::SlideError::REMOTE_FETCH_FAILED,
                                                      "the test's transport lost its connection");
    // The header: failed, then dropped, then landed; each time the same range is asked for again.
    FetchRequest header = hold_next(phantom);
    const ByteRange range = header.range;
    CHECK(header.complete(broken).message == broken.message);
    { const FetchRequest dropped = hold_next(phantom); CHECK(dropped.range == range); }
    header = hold_next(phantom);
    CHECK(header.range == range);
    write_range(remote, header);
    CHECK(header.complete(Iris::Result::success()).succeeded());
    const Iris::Result twice = header.complete(Iris::Result::success());
    CHECK(twice.failed());
    CHECK(twice.code == static_cast<std::uint32_t>(IrisSlide::SlideError::REMOTE_FETCH_FAILED));
    Iris::Result landed = Iris::Result::success();
    REQUIRE(fetch_once(phantom, remote, landed));   // the structure
    REQUIRE(landed.succeeded());
    IrisSlide::Slide slide;
    REQUIRE(IrisSlide::get_phantom_slide(phantom, slide).succeeded());

    // A request for tiles: failed, then dropped; its tile stays not resident and is asked for again.
    const IrisSlide::TileReadDesc desc {.slide = slide, .layer = 1, .tile = 7};
    IrisSlide::TileGetInfo got;
    REQUIRE(IrisSlide::get_tile(desc, got).succeeded());
    FetchRequest tiles_request = hold_next(phantom);
    const ByteRange tiles_range = tiles_request.range;
    CHECK(tiles_request.complete(broken).message == broken.message);
    { const FetchRequest dropped = hold_next(phantom); CHECK(dropped.range == tiles_range); }
    REQUIRE(IrisSlide::get_tile(desc, got).succeeded());
    CHECK_FALSE(got.resident);
    CHECK(drain(phantom, remote) == 1);
    REQUIRE(IrisSlide::get_tile(desc, got).succeeded());
    CHECK(got.resident);
}

TEST_CASE("Header bytes that are not an Iris file are refused with IFE's own Result, naming the source", "[Phantom_01]")
{
    const encoder_test::ScratchFolder folder("phantom");
    Remote remote = remote_of(write_jpeg_slide(folder.path));
    remote[0] = std::byte {0};   // the magic number's first byte
    IrisSlide::Phantom phantom;
    REQUIRE(IrisSlide::create_phantom({.source = "test:damaged", .file_size = remote.size(), .request_size = REQUEST_SIZE}, phantom).succeeded());
    FetchRequest header = hold_next(phantom);
    write_range(remote, header);
    const Iris::Result landed = header.complete(Iris::Result::success());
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
    IrisSlide::Phantom phantom;
    REQUIRE(IrisSlide::create_phantom({.file_size = remote.size(), .request_size = REQUEST_SIZE}, phantom).succeeded());
    Iris::Result landed = Iris::Result::success();
    REQUIRE(fetch_once(phantom, remote, landed));   // the header
    REQUIRE(landed.succeeded());
    REQUIRE(fetch_once(phantom, remote, landed));   // the structure
    CHECK(landed.failed());
    CHECK(landed.domain == Iris::Domain::IRIS_FILE_EXTENSION);
    IrisSlide::Slide slide;
    CHECK(IrisSlide::get_phantom_slide(phantom, slide).message == landed.message);
}

TEST_CASE("A request the phantom's capacity cannot hold is refused naming the sizes, and its tiles stay wanted",
          "[Phantom_04]")
{
    const encoder_test::ScratchFolder folder("phantom");
    const Remote remote = remote_of(write_jpeg_slide(folder.path));
    constexpr std::uint64_t ROOM = 1;   // the bytes kept for tiles: less than any tile
    constexpr Iris::TileIndex GLOBAL = JPEG_LAYERS[0].across * JPEG_LAYERS[0].down;   // layer 1, tile 0
    // A phantom of @p capacity, opened, its Slide in @p slide and layer 1's tile 0 read, so wanted.
    const auto wanting = [&remote](std::uint64_t capacity, IrisSlide::Slide& slide) {
        IrisSlide::Phantom phantom;
        REQUIRE(IrisSlide::create_phantom({.file_size = remote.size(), .request_size = REQUEST_SIZE, .capacity = capacity}, phantom).succeeded());
        Iris::Result landed = Iris::Result::success();
        for (std::size_t opening = 0; opening < OPENING_REQUESTS; ++opening) {
            REQUIRE(fetch_once(phantom, remote, landed));
            REQUIRE(landed.succeeded());
        }
        REQUIRE(IrisSlide::get_phantom_slide(phantom, slide).succeeded());
        IrisSlide::TileGetInfo got;
        REQUIRE(IrisSlide::get_tile({.slide = slide, .layer = 1, .tile = 0}, got).succeeded());
        REQUIRE_FALSE(got.resident);
        return phantom;
    };
    // The request a phantom with room for every tile asks for, from the same read.
    IrisSlide::Slide roomy_slide;
    const IrisSlide::Phantom roomy = wanting(0, roomy_slide);
    Iris::File::Size asked_size = 0;
    bool asked = false;
    REQUIRE(IrisSlide::fetch_missing(roomy, [&asked_size](FetchRequest&& request) noexcept { asked_size = request.range.size; }, asked)
                .succeeded());
    REQUIRE(asked);
    IrisSlide::Slide slide;
    const IrisSlide::Phantom phantom = wanting(ROOM, slide);
    for (int attempt = 0; attempt < 2; ++attempt) {   // refused, and refused again: the tile is still wanted
        bool requested = true;
        const Iris::Result taken = IrisSlide::fetch_missing(phantom, [](FetchRequest&&) noexcept {}, requested);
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

TEST_CASE("A request is held to the room left for tiles: a phantom with room for one tile lands the tile a read wanted",
          "[Phantom_04]")
{
    const encoder_test::ScratchFolder folder("phantom");
    const Remote remote = remote_of(write_wide_slide(folder.path));
    constexpr std::uint64_t ROOM = WIDE_TILE + WIDE_TILE / 4;   // one tile, and less than a second
    IrisSlide::Phantom phantom;
    REQUIRE(IrisSlide::create_phantom({.file_size = remote.size(), .capacity = ROOM}, phantom).succeeded());
    Iris::Result landed = Iris::Result::success();
    for (std::size_t opening = 0; opening < OPENING_REQUESTS; ++opening) {
        REQUIRE(fetch_once(phantom, remote, landed));
        REQUIRE(landed.succeeded());
    }
    IrisSlide::Slide slide;
    REQUIRE(IrisSlide::get_phantom_slide(phantom, slide).succeeded());
    // A tile with free tiles on both sides in the file, so a request's least would take a neighbor.
    const IrisSlide::TileReadDesc desc {.slide = slide, .layer = 1, .tile = 0};
    IrisSlide::TileGetInfo got;
    REQUIRE(IrisSlide::get_tile(desc, got).succeeded());
    REQUIRE_FALSE(got.resident);
    REQUIRE(fetch_once(phantom, remote, landed));
    INFO(landed.message);
    CHECK(landed.succeeded());
    REQUIRE(IrisSlide::get_tile(desc, got).succeeded());
    CHECK(got.resident);
}

TEST_CASE("A phantom given no request size sizes it from the link: where the round trip outlasts the transfers, its requests grow",
          "[Phantom_04]")
{
    const encoder_test::ScratchFolder folder("phantom");
    const Remote remote = remote_of(write_wide_slide(folder.path));
    IrisSlide::Phantom phantom;
    REQUIRE(IrisSlide::create_phantom({.file_size = remote.size()}, phantom).succeeded());
    std::vector<Iris::File::Size> sizes;
    std::vector<Iris::Result> landed;
    const auto slow = [&remote, &sizes, &landed](FetchRequest&& request) noexcept {
        std::this_thread::sleep_for(ROUND_TRIP);
        write_range(remote, request);
        if (request.tiles > 0) sizes.push_back(request.range.size);
        landed.push_back(request.complete(Iris::Result::success()));
    };
    for (std::size_t opening = 0; opening < OPENING_REQUESTS; ++opening) {
        bool requested = false;
        REQUIRE(IrisSlide::fetch_missing(phantom, slow, requested).succeeded());
        REQUIRE(requested);
    }
    IrisSlide::Slide slide;
    REQUIRE(IrisSlide::get_phantom_slide(phantom, slide).succeeded());
    REQUIRE(slide);
    // One tile at a time, in file order: each read finds the next tile not resident, and its request
    // takes the free tiles after it up to the request's least.
    for (Iris::TileIndex global = 0; global < WIDE_TILES; ++global) {
        const auto [layer, tile] = place_of(WIDE_LAYERS, global);
        IrisSlide::TileGetInfo got;
        REQUIRE(IrisSlide::get_tile({.slide = slide, .layer = layer, .tile = tile}, got).succeeded());
        if (got.resident) continue;
        bool requested = false;
        REQUIRE(IrisSlide::fetch_missing(phantom, slow, requested).succeeded());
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

TEST_CASE("A phantom whose transport carries many requests hands out one request a run of wanted tiles, before any lands",
          "[Phantom_04]")
{
    const encoder_test::ScratchFolder folder("phantom");
    const Remote remote = remote_of(write_wide_slide(folder.path));
    IrisSlide::Phantom phantom;
    REQUIRE(IrisSlide::create_phantom({.file_size = remote.size(), .in_flight = IrisSlide::RequestsInFlight::MANY}, phantom)
                .succeeded());
    Iris::Result landed = Iris::Result::success();
    for (std::size_t opening = 0; opening < OPENING_REQUESTS; ++opening) {
        REQUIRE(fetch_once(phantom, remote, landed));
        INFO(landed.message);
        REQUIRE(landed.succeeded());
    }
    IrisSlide::Slide slide;
    REQUIRE(IrisSlide::get_phantom_slide(phantom, slide).succeeded());
    REQUIRE(slide);
    // write_wide_slide writes its tiles in index order, WIDE_TILE bytes each, so the finest layer's tiles
    // follow one another in the file, a few bytes of block framing between them. The opening moves under 32 KiB, and the highest rate times the
    // shortest time is at most the largest request's bytes, so the least is LINK_REQUEST_FLOOR (64 KiB,
    // two tiles) and the most four times that, whatever the timing: a request planned for one at a time
    // would carry two runs and the free tile between them.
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
        REQUIRE(held.size() <= RUNS.size());   // a phantom that hands out more than one request a run fails here
        const Iris::Result taken = IrisSlide::fetch_missing(
            phantom, [&held](FetchRequest&& request) noexcept { held.push_back(std::move(request)); }, requested);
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

TEST_CASE("Eight threads reading, fetching and landing at once leave every tile resident with the file's bytes",
          "[Phantom_03][Phantom_07]")
{
    const encoder_test::ScratchFolder folder("phantom");
    const std::filesystem::path path = write_jpeg_slide(folder.path);
    const Remote remote = remote_of(path);
    const Opened opened = open_phantom(remote);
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
            const Iris::Result taken = IrisSlide::fetch_missing(
                opened.phantom,
                [&remote, &failed](FetchRequest&& request) noexcept {
                    write_range(remote, request);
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
