// Copyright (c) 2026 Aptix Bio
//
// RTM Testing_05, Api_07
// DecodeGoldens_30: the hosted decode goldens (tests/decode_goldens.cmake) read on every cell. Each
// tile of each golden slide is read through Iris-Slide's own read path (read_slide_tile, RGB; a
// Z-stack's shown plane), an AV1 tile's every frame by dav1d too, and each layer's decode is hashed;
// each layer's first tile is also got still encoded (get_tile, GetTile_34.1) and equals IFE's stream.
//
// Every decode is hashed and compared with its pin (tests/decode_goldens_pins.cmake,
// DECODE_GOLDEN_PIXELS), one value for every cell: the sources' pixels as their DICOM source reads
// them (the forward path's input) and each layer of each golden as it decodes (the backward path).
// A value with no pin fails naming the row to pin, so a pin is always taken from a run.
//
// The pixels are compared only when a layer's hash differs from its pin, since the hash already
// decides pass or fail and the comparison costs half the run: the comparison then says where and
// how far. The goldens are tissue, so a decoder that diverges shows, and every check names a decoy
// it must beat, so a tile in the wrong place or a plane out of Z order fails even when its pixels
// are good.
// - Full resolution: each tile within TOP_FLOOR_DB of its own source tile, and nearer it than any
//   neighbor's or than the tile at its transposed position.
// - Every layer of a Z-stack: frame k nearer plane k than any other plane.
// - Lower layers: each tile nearer a box reduction of its own position and plane than of a
//   neighbor's. The encoder's Mitchell-Netravali kernel keeps more detail than a box, so the two
//   differ at every edge (25-28 dB measured on these goldens); the floor there is loose and the
//   decoys do the placing.
// Each AV1 frame's structure is checked on every run: frame 0 the key frame and every later frame
// an inter frame, BT.601 at full range.
//
// The forward path is sampled: this build's AV1 tile encoder, over a few full-resolution source
// tiles, gives the streams' pinned SHA-256 for this build and CPU path (DECODE_GOLDEN_TILE_ENCODES).
// A tile is encoded on one thread from its source pixels alone, so a sampled tile's stream is the
// golden's own tile stream on the cell that made it. The whole files are compared by the
// encode_goldens_full tests, which run on request.
//
// Each check is its own test case and its own ctest, so a parallel ctest runs them side by side.
//
// Hidden from the default run ([.goldens]) and registered as the `decode_golden_<name>` tests,
// which need the `decode_goldens_fetch` test's folder (tests/CMakeLists.txt).
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <future>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "IrisBuffer.hpp"
#include "IrisFileExtension.hpp"
#include "IrisSlideAv1Tiles.hpp"
#include "IrisSlideCore.hpp"
#include "IrisSlideEncoderCipher.hpp"
#include "IrisSlideFidelity.hpp"
#include "IrisSlideFrameCodec.hpp"
#include "IrisSlideSource.hpp"
#include "IrisSlideTiles.hpp"
#include "dav1d_support.hpp"
#include "decode_goldens_pins.hpp"
#include "encoder_log.hpp"
#include "encoder_test_support.hpp"
#include "sha256.hpp"

namespace {
constexpr std::size_t SIDE = IrisSlide::RECUT_TILE;
constexpr std::size_t RGB = 3;
constexpr std::size_t RGB_TILE = SIDE * SIDE * RGB;
constexpr std::uint32_t GRID = 8;                // tiles across and down at full resolution
constexpr std::size_t FULL = GRID * SIDE;        // 2048 pixels
constexpr double TOP_FLOOR_DB = 33.0;            // measured 35.2 (JPEG) and 36.3 (AV1) worst on these goldens
constexpr double LOWER_FLOOR_DB = 22.0;          // against a box reduction; measured 25-28 dB worst
// JFIF's YCbCr to RGB (BT.601 at full range), the color D22 writes AV1 tiles in.
constexpr double CR_TO_R = 1.402, CB_TO_G = 0.344136, CR_TO_G = 0.714136, CB_TO_B = 1.772;
constexpr double CHROMA_ZERO = 128.0;
constexpr int FULL_RANGE = 1;                    // dav1d's color_range for full range
constexpr std::uint8_t WHITE = 0xFF;             // a derived layer's padding past the slide (D15)
constexpr std::uint32_t STACK_PLANES = 5;        // the Z-stack goldens' focal planes
constexpr int BLOCK = 3, RADIUS = BLOCK / 2, CENTER = BLOCK * BLOCK / 2;   // a tile's 3 x 3 neighborhood and its own place in it

/// The goldens, each one row of GOLDENS.
enum GoldenId : std::size_t { JPEG_S2, AV1_S2, Z5_S2, JPEG_S4, AV1_S4, Z5_S4 };
constexpr const char* SOURCE_SINGLE = "src/grid_8x8/grid_8x8.dcm";
constexpr const char* SOURCE_Z5 = "src/grid_8x8_z5/grid_8x8_z5.dcm";
struct Golden {
    const char*          slide;     // under the goldens folder
    const char*          source;    // the lossless source it was encoded from
    Iris::File::Encoding encoding;
    std::uint32_t        planes;
    std::size_t          layers;    // layer step 2: 8, 4, 2, 1 tiles across; step 4: 8, 2, 1
};
constexpr std::array GOLDENS {
    Golden {"iris/grid_8x8.jpeg.iris",         SOURCE_SINGLE, Iris::File::TILE_ENCODING_JPEG, 1, 4},
    Golden {"iris/grid_8x8.av1.iris",          SOURCE_SINGLE, Iris::File::TILE_ENCODING_AV1,  1, 4},
    Golden {"iris/grid_8x8_z5.av1.iris",       SOURCE_Z5,     Iris::File::TILE_ENCODING_AV1,  STACK_PLANES, 4},
    Golden {"iris/step4/grid_8x8.jpeg.iris",   SOURCE_SINGLE, Iris::File::TILE_ENCODING_JPEG, 1, 3},
    Golden {"iris/step4/grid_8x8.av1.iris",    SOURCE_SINGLE, Iris::File::TILE_ENCODING_AV1,  1, 3},
    Golden {"iris/step4/grid_8x8_z5.av1.iris", SOURCE_Z5,     Iris::File::TILE_ENCODING_AV1,  STACK_PLANES, 3},
};

std::filesystem::path goldens_folder()
{
#ifdef IRIS_SLIDE_GOLDENS
    return IRIS_SLIDE_GOLDENS;
#else
    FAIL("IRIS_SLIDE_GOLDENS is unset; tests/CMakeLists.txt defines it as the fetch test's folder");
    return {};
#endif
}

using Pins = std::span<const std::string_view>;   // a list of tests/decode_goldens_pins.cmake

/// Whether @p pins holds the row @p key ("a|b|") followed by @p sha256.
bool is_pinned(Pins pins, const std::string& key, const std::string& sha256)
{
    return std::find(pins.begin(), pins.end(), key + sha256) != pins.end();
}

/// Checks @p sha256 against the pin of @p key in @p pins, the list named @p list; with no pin,
/// fails naming the row to add.
void check_pin(Pins pins, const char* list, const std::string& key, const std::string& sha256)
{
    const auto pin = std::find_if(pins.begin(), pins.end(), [&key](std::string_view p) { return p.starts_with(key); });
    if (pin == pins.end()) {
        FAIL_CHECK("no pin in " << list << " for: \"" << key << sha256 << "\"");
        return;
    }
    INFO("got: \"" << key << sha256 << "\"");
    CHECK(pin->substr(key.size()) == sha256);
}

/// The key of what @p path's layer @p layer decodes to, in DECODE_GOLDEN_PIXELS.
std::string pixels_key(std::string_view path, std::size_t layer) { return std::string(path) + "|" + std::to_string(layer) + "|"; }

/// The full-resolution source, every plane as RGB: plane-major, then tile-major in row order.
using SourcePixels = std::vector<std::uint8_t>;

/// Full-resolution tile @p t of plane @p p.
std::span<const std::uint8_t> source_tile(const SourcePixels& source, std::uint32_t p, std::uint32_t t)
{
    return std::span(source).subspan((std::size_t{p} * GRID * GRID + t) * RGB_TILE, RGB_TILE);
}

/// Tile @p t's planes, as read_tile wrote them (RGBA, plane after plane), into @p source as RGB.
void copy_tile(std::span<const std::uint8_t> rgba, std::uint32_t planes, std::uint32_t t, SourcePixels& source)
{
    for (std::uint32_t p = 0; p < planes; ++p) {
        std::uint8_t* out = source.data() + (std::size_t{p} * GRID * GRID + t) * RGB_TILE;
        const std::uint8_t* in = rgba.data() + std::size_t{p} * SIDE * SIDE * IrisSlide::RGBA_BYTES;
        for (std::size_t i = 0; i < SIDE * SIDE; ++i)
            std::copy_n(in + i * IrisSlide::RGBA_BYTES, RGB, out + i * RGB);
    }
}

/// Every full-resolution tile of @p path, RGBA, its planes back to back, tiles in row order, as the
/// encoder's DICOM source reads them; one task per row of tiles, as the encoder's workers read.
std::vector<std::uint8_t> source_rgba(std::string_view path, std::uint32_t planes)
{
    const auto source = IrisSlide::open_source(goldens_folder() / path);
    REQUIRE(source->planes() == planes);
    REQUIRE(source->size().width == FULL);
    REQUIRE(source->size().height == FULL);
    const std::size_t tile_bytes = planes * IrisSlide::TILE_BYTES;
    std::vector<std::uint8_t> out(GRID * GRID * tile_bytes);
    std::vector<std::future<void>> rows;
    for (std::uint32_t y = 0; y < GRID; ++y)
        rows.push_back(std::async(std::launch::async, [&source, &out, tile_bytes, y] {
            for (std::uint32_t x = 0; x < GRID; ++x)
                source->read_tile(x, y, std::span(out).subspan((std::size_t{y} * GRID + x) * tile_bytes, tile_bytes));
        }));
    for (auto& row : rows) row.get();   // rethrows a read's exception here, on the test's thread
    return out;
}

/// @p path's pixels as RGB, what a layer whose hash differs is compared with.
SourcePixels source_pixels(std::string_view path, std::uint32_t planes)
{
    const std::vector<std::uint8_t> rgba = source_rgba(path, planes);
    const std::size_t tile_bytes = planes * IrisSlide::TILE_BYTES;
    SourcePixels out(std::size_t{planes} * GRID * GRID * RGB_TILE);
    for (std::uint32_t t = 0; t < GRID * GRID; ++t) copy_tile(std::span(rgba).subspan(t * tile_bytes, tile_bytes), planes, t, out);
    return out;
}

/// @p path's pixels hashed as its DICOM source reads them, against its pin.
void check_source(std::string_view path, std::uint32_t planes)
{
    sha256_test::Sha256 hash;
    hash.update(source_rgba(path, planes));
    check_pin(DECODE_GOLDEN_PIXELS, "DECODE_GOLDEN_PIXELS", pixels_key(path, 0), hash.hex());
}

/// Channel @p c of plane @p p averaged over the @p factor x @p factor block at full-resolution (x0, y0).
std::uint8_t box_mean(const SourcePixels& source, std::uint32_t p, std::size_t x0, std::size_t y0, std::size_t factor, std::size_t c)
{
    unsigned sum = 0;
    for (std::size_t y = y0; y < y0 + factor; ++y)
        for (std::size_t x = x0; x < x0 + factor; ++x)
            sum += source_tile(source, p, std::uint32_t((y / SIDE) * GRID + x / SIDE))[((y % SIDE) * SIDE + x % SIDE) * RGB + c];
    return static_cast<std::uint8_t>(sum / (factor * factor));
}

/// What one layer's tiles are compared with.
struct LayerView {
    const SourcePixels& source;
    std::size_t         side;      // the layer's width and height in pixels
    std::uint32_t       across;    // tiles across (and down: the goldens are square)
    bool                top;       // the full-resolution layer
};

/// The reference for tile @p t of plane @p p: at full resolution the source tile, below it a box
/// reduction of the source; @p valid receives the pixels across and down that lie inside the layer.
std::vector<std::uint8_t> reference(const LayerView& view, std::uint32_t p, std::uint32_t t, std::size_t& valid)
{
    if (view.top) {
        valid = SIDE;
        const auto tile = source_tile(view.source, p, t);
        return {tile.begin(), tile.end()};
    }
    const std::size_t factor = FULL / view.side, tx = t % view.across, ty = t / view.across;
    valid = std::min(SIDE, view.side - std::min(view.side, tx * SIDE));
    std::vector<std::uint8_t> out(RGB_TILE, WHITE);
    for (std::size_t y = 0; y < valid; ++y)
        for (std::size_t i = 0; i < valid * RGB; ++i)
            out[y * SIDE * RGB + i] = box_mean(view.source, p, (tx * SIDE + i / RGB) * factor, (ty * SIDE + y) * factor, factor, i % RGB);
    return out;
}

/// PSNR over the top-left @p valid x @p valid pixels of two RGB tiles.
double psnr(std::span<const std::uint8_t> a, std::span<const std::uint8_t> b, std::size_t valid)
{
    double squared = 0;
    for (std::size_t y = 0; y < valid; ++y)
        for (std::size_t i = y * SIDE * RGB; i < (y * SIDE + valid) * RGB; ++i)
            squared += (double(a[i]) - double(b[i])) * (double(a[i]) - double(b[i]));
    return encoder_test::psnr_db(squared, double(valid * valid * RGB));
}

std::uint8_t clamped(double v) { return static_cast<std::uint8_t>(std::clamp(std::lround(v), 0L, long{WHITE})); }
/// A 4:2:0 plane as RGB at BT.601 full range, each chroma sample covering its 2 x 2 pixels.
std::vector<std::uint8_t> rgb_of(const dav1d_test::DecodedPlane& plane)
{
    std::vector<std::uint8_t> out(RGB_TILE);
    for (std::size_t i = 0; i < SIDE * SIDE; ++i) {
        const std::size_t chroma = (i / SIDE / dav1d_test::CHROMA_STEP) * dav1d_test::CHROMA_SIDE +
                                   (i % SIDE) / dav1d_test::CHROMA_STEP;
        const double luma = plane.luma[i], cb = plane.cb[chroma] - CHROMA_ZERO, cr = plane.cr[chroma] - CHROMA_ZERO;
        out[i * RGB + 0] = clamped(luma + CR_TO_R * cr);
        out[i * RGB + 1] = clamped(luma - CB_TO_G * cb - CR_TO_G * cr);
        out[i * RGB + 2] = clamped(luma + CB_TO_B * cb);
    }
    return out;
}

/// One tile as read (RGB) and an AV1 tile's frames.
struct DecodedTile {
    std::vector<std::uint8_t>            rgb;
    std::vector<dav1d_test::DecodedPlane> frames;
};

/// A layer's two hashes: what read_slide_tile returns, and an AV1 layer's frames' Y, Cb and Cr.
struct LayerHash { sha256_test::Sha256 read, frames; };

/// One tile read through IrisSlide::read_slide_tile and, for AV1, its every frame decoded by dav1d,
/// each added to its hash of @p hash.
DecodedTile decoded_tile(const Golden& golden, const IrisSlide::Slide& slide, const Iris::File::Parser& parser,
                         std::uint32_t layer, std::uint32_t tile, LayerHash& hash)
{
    std::span<const Iris::BYTE> stream;
    REQUIRE(parser.tile(layer, tile, stream).succeeded());
    REQUIRE_FALSE(stream.empty());
    std::uint16_t planes = 0;
    REQUIRE(parser.tile_planes(layer, tile, planes).succeeded());
    REQUIRE(planes == golden.planes);
    DecodedTile out;
    const Iris::Buffer read = IrisSlide::read_slide_tile({.slide = slide, .layerIndex = layer, .tileIndex = tile,
                                                          .desiredFormat = Iris::FORMAT_R8G8B8});
    REQUIRE(read);
    REQUIRE(read->size() == RGB_TILE);
    const auto* pixels = static_cast<const std::uint8_t*>(read->data());
    out.rgb.assign(pixels, pixels + RGB_TILE);
    hash.read.update(out.rgb);
    if (golden.encoding == Iris::File::TILE_ENCODING_JPEG) return out;
    out.frames = dav1d_test::decode({reinterpret_cast<const std::uint8_t*>(stream.data()), stream.size()});
    REQUIRE(out.frames.size() == golden.planes);
    for (std::size_t k = 0; k < out.frames.size(); ++k) {
        const auto& frame = out.frames[k];
        INFO("frame " << k);
        REQUIRE(frame.layout == DAV1D_PIXEL_LAYOUT_I420);
        REQUIRE(frame.sequence.mtrx == DAV1D_MC_BT601);
        REQUIRE(frame.sequence.color_range == FULL_RANGE);
        REQUIRE(frame.frame_type == (k == 0 ? DAV1D_FRAME_TYPE_KEY : DAV1D_FRAME_TYPE_INTER));
        hash.frames.update(frame.luma);
        hash.frames.update(frame.cb);
        hash.frames.update(frame.cr);
    }
    return out;
}

/// @p tile's planes as RGB.
std::vector<std::vector<std::uint8_t>> rgb_planes(const DecodedTile& tile)
{
    if (tile.frames.empty()) return {tile.rgb};
    std::vector<std::vector<std::uint8_t>> out;
    for (const auto& frame : tile.frames) out.push_back(rgb_of(frame));
    return out;
}

/// The tiles a misplaced tile @p t would most likely be: its neighbors and its transpose.
std::vector<std::uint32_t> decoy_tiles(std::uint32_t t, std::uint32_t across)
{
    const int x = int(t % across), y = int(t / across), n = int(across);
    std::vector<std::uint32_t> out;
    for (int d = 0; d < BLOCK * BLOCK; ++d) {
        const int nx = x + d % BLOCK - RADIUS, ny = y + d / BLOCK - RADIUS;
        if (d != CENTER && nx >= 0 && ny >= 0 && nx < n && ny < n) out.push_back(std::uint32_t(ny * n + nx));
    }
    if (x != y) out.push_back(std::uint32_t(x * n + y));
    return out;
}

/// Tile @p t's decoded @p planes against their references, its decoy tiles and its decoy planes.
void check_tile(const LayerView& view, const std::vector<std::vector<std::uint8_t>>& planes, std::uint32_t t)
{
    for (std::uint32_t k = 0; k < planes.size(); ++k) {
        INFO("plane " << k);
        std::size_t valid = SIDE;
        const double db = psnr(planes[k], reference(view, k, t, valid), valid);
        CHECK(db >= (view.top ? TOP_FLOOR_DB : LOWER_FLOOR_DB));
        for (const std::uint32_t other : decoy_tiles(t, view.across)) {
            std::size_t other_valid = SIDE;
            const auto decoy = reference(view, k, other, other_valid);
            INFO("decoy tile " << other);
            CHECK(psnr(planes[k], decoy, std::min(valid, other_valid)) < db);
        }
        for (std::uint32_t q = 0; q < planes.size(); ++q) {
            std::size_t q_valid = SIDE;
            INFO("decoy plane " << q);
            CHECK((q == k || psnr(planes[k], reference(view, q, t, q_valid), valid) < db));
        }
    }
}

/// @p golden's layer @p layer decoded and hashed against its pin; a hash that differs is
/// followed by each tile's pixels against its references, so the failure says where and how far.
void check_layer(const Golden& golden, const IrisSlide::Slide& slide,
                 const Iris::File::Parser& parser, const Iris::File::Abstraction::TileTable& table, std::size_t layer)
{
    const auto& top = table.extent.layers.back();
    const auto& extent = table.extent.layers[layer];
    const std::uint32_t tiles = extent.xTiles * extent.yTiles;
    // RTM Api_04: IFE's global tile index counts the tiles of every layer before this one.
    std::uint64_t base = 0;
    for (std::size_t below = 0; below < layer; ++below) base += std::uint64_t{table.extent.layers[below].xTiles} * table.extent.layers[below].yTiles;
    IrisSlide::TileReadInfo last;
    REQUIRE(IrisSlide::get_tile_read_info({.slide = slide, .layer = std::uint32_t(layer), .tile = tiles - 1}, last).succeeded());
    CHECK(last.global_index == base + tiles - 1);
    CHECK(last.scale == extent.scale);
    LayerHash hash;
    std::vector<DecodedTile> decoded;
    for (std::uint32_t t = 0; t < tiles; ++t) decoded.push_back(decoded_tile(golden, slide, parser, std::uint32_t(layer), t, hash));
    // What a JPEG slide's read gives is its one decode; an AV1 slide's has a row of its own, "<slide>#read".
    const bool is_av1 = golden.encoding == Iris::File::TILE_ENCODING_AV1;
    const std::string read_key = pixels_key(std::string(golden.slide) + (is_av1 ? "#read" : ""), layer), read = hash.read.hex();
    check_pin(DECODE_GOLDEN_PIXELS, "DECODE_GOLDEN_PIXELS", read_key, read);
    bool is_as_pinned = is_pinned(DECODE_GOLDEN_PIXELS, read_key, read);
    if (is_av1) {
        const std::string key = pixels_key(golden.slide, layer), frames = hash.frames.hex();
        check_pin(DECODE_GOLDEN_PIXELS, "DECODE_GOLDEN_PIXELS", key, frames);
        is_as_pinned = is_as_pinned && is_pinned(DECODE_GOLDEN_PIXELS, key, frames);
    }
    if (is_as_pinned) return;
    const SourcePixels source = source_pixels(golden.source, golden.planes);
    const LayerView view {.source = source, .side = static_cast<std::size_t>(std::lround(static_cast<double>(FULL) * extent.scale / top.scale)),
                          .across = extent.xTiles, .top = layer + 1 == golden.layers};
    for (std::uint32_t t = 0; t < tiles; ++t) {
        INFO("layer " << layer << ", tile " << t);
        check_tile(view, rgb_planes(decoded[t]), t);
    }
}

/// Every layer of @p golden decoded and checked.
void check_slide(const Golden& golden)
{
    const std::filesystem::path folder = goldens_folder();
    INFO(golden.slide);
    Iris::File::Parser parser;
    REQUIRE(Iris::File::create_parser({.filepath = folder / golden.slide}, parser).succeeded());
    REQUIRE(parser.validate_file_structure().succeeded());
    const Iris::File::Abstraction::File* file = nullptr;
    REQUIRE(parser.abstraction(file).succeeded());
    const auto& table = file->tileTable;
    REQUIRE(table.encoding == golden.encoding);
    REQUIRE(table.extent.layers.size() == golden.layers);
    REQUIRE(table.extent.layers.back().xTiles == GRID);
    REQUIRE(table.extent.layers.back().yTiles == GRID);
    const IrisSlide::Slide slide = IrisSlide::open_slide({.filePath = (folder / golden.slide).string()});
    REQUIRE(slide);
    for (std::size_t layer = 0; layer < golden.layers; ++layer) {
        REQUIRE(table.planes[layer] == golden.planes);
        check_layer(golden, slide, parser, table, layer);
        // RTM Api_07: the layer's first tile is got as IFE hands it out, still encoded.
        IrisSlide::TileGetInfo got;
        REQUIRE(IrisSlide::get_tile({.slide = slide, .layer = std::uint32_t(layer)}, got).succeeded());
        std::span<const Iris::File::BYTE> stream;
        REQUIRE(parser.tile(std::uint32_t(layer), 0, stream).succeeded());
        REQUIRE(got.stream);
        REQUIRE(got.bytes == stream.size());
        CHECK(std::equal(stream.begin(), stream.end(), static_cast<const Iris::File::BYTE*>(got.stream->data())));
        CHECK(got.z_planes == golden.planes);
    }
}

// The full-resolution tiles whose AV1 encode is sampled: a corner, two interior tiles and the far corner.
constexpr std::array<std::uint32_t, 4> SAMPLED_TILES {0, 27, 36, 63};

/// This build's AV1 streams of SAMPLED_TILES of @p source, encoded as the golden was (quality
/// QUALITY_DEFAULT, effort EFFORT_DEFAULT, one thread), hashed against the pins of this build.
void check_tile_encodes(std::string_view golden, std::string_view path, std::uint32_t planes)
{
    const auto source = IrisSlide::open_source(goldens_folder() / path);
    REQUIRE(source->planes() == planes);
    std::vector<std::uint8_t> rgba(planes * IrisSlide::TILE_BYTES);
    sha256_test::Sha256 hash;
    for (const std::uint32_t t : SAMPLED_TILES) {
        source->read_tile(t % GRID, t / GRID, rgba);
        std::vector<std::span<const std::uint8_t>> ordered;
        for (std::uint32_t p = 0; p < planes; ++p)
            ordered.push_back(std::span<const std::uint8_t>(rgba).subspan(p * IrisSlide::TILE_BYTES, IrisSlide::TILE_BYTES));
        hash.update(IrisSlide::encode_av1_tile(ordered, IrisSlide::QUALITY_DEFAULT, IrisSlide::EFFORT_DEFAULT));
    }
    check_pin(DECODE_GOLDEN_TILE_ENCODES, "DECODE_GOLDEN_TILE_ENCODES", std::string(IRIS_SLIDE_PLATFORM) + "|" + std::string(golden) + "|", hash.hex());
}
} // namespace

TEST_CASE("The single-plane source's pixels are its pinned hash", "[.goldens][golden_source_single][Testing_05]")
{
    check_source(SOURCE_SINGLE, 1);
}
TEST_CASE("The Z-stack source's pixels are its pinned hash", "[.goldens][golden_source_z5][Testing_05]")
{
    check_source(SOURCE_Z5, STACK_PLANES);
}
#if IRIS_SLIDE_IRIS_HTJ2K
// RTM Decode_15
// FramesThroughSimd_46.3: every frame of both golden sources decodes through Iris-HTJ2K, refusing none, to the pixels
// OpenJPEG decodes from the same codestream, so the pinned source hashes above hold with Iris-HTJ2K in OpenJPEG's place
// (decode_frame falls back to OpenJPEG on a refusal, which those hashes alone would not see).
TEST_CASE("Every golden source frame decodes through Iris-HTJ2K to OpenJPEG's pixels", "[.goldens][golden_htj2k_frames][Decode_15]")
{
    for (const auto& [path, planes] : {std::pair {SOURCE_SINGLE, std::uint32_t {1}}, std::pair {SOURCE_Z5, STACK_PLANES}}) {
        const std::unique_ptr<IrisSlide::Source> source = IrisSlide::open_source(goldens_folder() / path);
        const std::optional<IrisSlide::Source::FrameGrid> grid = source->frame_grid();
        REQUIRE(grid.has_value());
        const IrisSlide::FrameShape shape {grid->frame_columns, grid->frame_rows};
        std::vector<std::uint8_t> joined, ours(std::size_t {shape.columns} * shape.rows * RGB), openjpeg(ours.size());
        std::size_t frames = 0, refused = 0, differing = 0;
        for (std::uint32_t plane = 0; plane < planes; ++plane)
            for (std::uint32_t row = 0; row < grid->frames_down; ++row)
                for (std::uint32_t column = 0; column < grid->frames_across; ++column) {
                    const std::span<const std::uint8_t> codestream = source->frame_codestream(column, row, plane, joined);
                    REQUIRE_FALSE(codestream.empty());
                    ++frames;
                    const Iris::Result decoded = IrisSlide::decode_htj2k_frame(codestream, shape, ours);
                    if (decoded.failed()) {
                        ++refused;
                        continue;
                    }
                    IrisSlide::decode_jpeg2000_frame(codestream, IrisSlide::FrameColor::YCBCR, shape, openjpeg);
                    if (ours != openjpeg) ++differing;
                }
        INFO(path << ": " << frames << " frames, " << refused << " refused, " << differing << " differing from OpenJPEG");
        CHECK(frames == std::size_t {grid->frames_across} * grid->frames_down * planes);
        CHECK(refused == 0);
        CHECK(differing == 0);
    }
}
#endif
TEST_CASE("The JPEG golden at layer step 2 decodes to its pinned hashes", "[.goldens][golden_jpeg_s2][Testing_05]")
{
    check_slide(GOLDENS[JPEG_S2]);
}
TEST_CASE("The AV1 golden at layer step 2 decodes to its pinned hashes", "[.goldens][golden_av1_s2][Testing_05]")
{
    check_slide(GOLDENS[AV1_S2]);
}
TEST_CASE("The Z-stack golden at layer step 2 decodes to its pinned hashes", "[.goldens][golden_z5_s2][Testing_05]")
{
    check_slide(GOLDENS[Z5_S2]);
}
TEST_CASE("The JPEG golden at layer step 4 decodes to its pinned hashes", "[.goldens][golden_jpeg_s4][Testing_05]")
{
    check_slide(GOLDENS[JPEG_S4]);
}
TEST_CASE("The AV1 golden at layer step 4 decodes to its pinned hashes", "[.goldens][golden_av1_s4][Testing_05]")
{
    check_slide(GOLDENS[AV1_S4]);
}
TEST_CASE("The Z-stack golden at layer step 4 decodes to its pinned hashes", "[.goldens][golden_z5_s4][Testing_05]")
{
    check_slide(GOLDENS[Z5_S4]);
}
TEST_CASE("This build's AV1 encode of the sampled source tiles is its pinned hash", "[.goldens][golden_av1_tiles][Encode_12]")
{
    check_tile_encodes(GOLDENS[AV1_S2].slide, SOURCE_SINGLE, 1);
}
TEST_CASE("This build's AV1 encode of the sampled Z-stack tiles is its pinned hash", "[.goldens][golden_z5_tiles][Encode_12]")
{
    check_tile_encodes(GOLDENS[Z5_S2].slide, SOURCE_Z5, STACK_PLANES);
}

// RTM Testing_05 (CipherGoldens_32.17): each cipher golden as the recipe made it
// (tools/decode_goldens/cipher_goldens.py): its slide model under the RGB corrections contract with
// its codebook and index streams for the finest layer, the scanner's I2S 0.1 pairs with the slide's
// identifier a TEST- value marked as not PHI, and a synthetic patient's FHIR bundle as its clinical
// stream, marked as test data; and its scores pinned, the target a viewer's test holds its drawing to.
/// The recipe's patient bundle as the clinical stream holds it (cipher_goldens.py, patient_stream):
/// its length in bytes, the same in both cipher goldens.
constexpr std::size_t GOLDEN_PATIENT_BYTES = 2316;
TEST_CASE("The cipher goldens carry their model, codebook, I2S pairs and test patient, and their scores are pinned", "[.goldens][golden_cipher][Testing_05][Api_10]")
{
    for (const char* path : {"cipher/grid_8x8.jpeg.cpu.iris", "cipher/grid_8x8.av1.cpu.iris"}) {
        INFO(path);
        const std::filesystem::path file = goldens_folder() / path;
        const IrisSlide::Slide slide = IrisSlide::open_slide({.filePath = file.string()});
        REQUIRE(slide);
        IrisSlide::SlideInfo info;
        REQUIRE(IrisSlide::get_slide_info(slide, info).succeeded());
        IrisSlide::CipherGetInfo cipher;
        REQUIRE(IrisSlide::get_cipher({.slide = slide, .layer = static_cast<std::uint32_t>(info.extent.layers.size() - 1)}, cipher).succeeded());
        CHECK(cipher.model.contract == Iris::File::constants::ModelContracts::MODEL_CONTRACT_RGB_CORRECTIONS);
        CHECK(cipher.codebook.entries == IrisSlide::CODEBOOK_ENTRIES_DEFAULT);   // the recipe encodes at the default (D37)
        CHECK(cipher.tile_streams == Iris::File::constants::CipherStreams::CIPHER_STREAM_VQ_INDICES);
        const auto& attributes = info.metadata.attributes;
        CHECK(attributes.type == IrisSlide::METADATA_I2S);
        CHECK(attributes.version == 1);   // I2S 0.1, major << 8 | minor
        REQUIRE(attributes.contains("DigitalImageIdentifier"));
        CHECK(attributes.at("DigitalImageIdentifier") == u8"TEST-S26-000001-A1-1");
        CHECK(attributes.at("DigitalImageIdentifierIsPHI") == u8"false");
        REQUIRE(IrisSlide::validate_slide({.filePath = file.string()}).succeeded());
        // RTM Api_10: the patient read through the public call, as the recipe appended it.
        IrisSlide::ClinicalStreamInfo clinical;
        REQUIRE(IrisSlide::get_clinical_stream(slide, clinical).succeeded());
        CHECK(clinical.encoding == Iris::File::constants::ClinicalEncodings::CLINICAL_FHIR_JSON);
        REQUIRE(clinical.stream);
        const std::string_view stream(static_cast<const char*>(clinical.stream->data()), clinical.stream->size());
        CHECK(stream.size() == GOLDEN_PATIENT_BYTES);
        CHECK(stream.starts_with(R"({"entry":)"));
        CHECK(stream.find(R"("resourceType":"Bundle")") != std::string_view::npos);
        CHECK(stream.find(R"("code":"HTEST")") != std::string_view::npos);
        CHECK(stream.find(R"("value":"TEST-0000001")") != std::string_view::npos);
        const std::string key = std::string(path) + "|";
        CHECK(std::ranges::any_of(DECODE_GOLDEN_CIPHER_SCORES, [&key](std::string_view pin) { return pin.starts_with(key); }));
    }
}

// RTM Encode_20, Encode_24, Testing_05
// QuantizedModel_32.28: the cipher's round trip on the decode goldens' single-plane source, scored
// against its lossless pixels as a reader would see them. The source is encoded with the reference
// model as the cipher goldens were made; the encoder's own scores (its log) are held to the cipher
// goldens' pins (fp16); and each finest tile is read back through read_tile as a caller reads it,
// asking for nothing but the tile, and scored against the source: with ONNX Runtime in the build,
// read_tile applies the slide's model and codebook itself (ReadTileCorrected_37.3), which must give the
// encoder's final score; without it, the tile as decoded, the encoder's decoded score.
namespace {
/// The least the model must lift the goldens' tiles above their decode, in dB: the cipher goldens'
/// models give 1.71 (JPEG) and 1.69 (AV1).
constexpr double MIN_ROUND_TRIP_GAIN_DB = 1.0;
/// How far the corrected read may lie from the encoder's final score, in dB: ONNX Runtime runs the
/// fp16 graph within 0.022 of an 8-bit level of the encoder's inference, and the quantized graph
/// equal to it.
constexpr double ROUND_TRIP_TOLERANCE_DB = 0.01;
/// The log's precision: its scores are written to four decimals, so a read equal to the logged
/// tiles lies within this of the logged score.
constexpr double LOG_PRECISION_DB = 0.0001;
/// The log's score keys, in the order a DECODE_GOLDEN_CIPHER_SCORES row holds their values.
constexpr std::array<std::string_view, 4> SCORE_KEYS {"final_psnr_db", "final_ssim", "network_psnr_db", "decoded_psnr_db"};
/// How far an fp16 re-encode's model and final scores may sit from the hosted golden's pins (OrtInference_45.14):
/// its inference is ONNX Runtime's binary16 run, which rounds by the machine's ONNX Runtime, two 8-bit levels at
/// most a value (D46's amendment); measured 2026-12-11 on macOS arm64 at 0.0005 dB and 0.000007 SSIM. The scores
/// as decoded and the quantized model's are exact.
constexpr double FP16_PIN_TOLERANCE_DB = 0.02;
constexpr double FP16_PIN_TOLERANCE_SSIM = 0.0002;
/// Whether a round trip's scores are pinned exactly, the quantized model's, or within FP16_PIN_TOLERANCE_*.
enum class PinRule : std::uint8_t { EXACT, FP16_TOLERANCE };

/// The value of @p key in the encoder's log at @p path.
std::string log_value(const std::filesystem::path& path, std::string_view key)
{
    return encoder_test::value_of(encoder_test::read_log(path), key);
}

/// The PSNR of @p squared_error summed over @p values 8-bit values.
double psnr_of(double squared_error, std::size_t values)
{
    return encoder_test::psnr_db(squared_error, static_cast<double>(values));
}

struct RoundTrip {
    double read_psnr = 0.0;      ///< the finest tiles as read_tile returns them, against the lossless source
    double decoded_psnr = 0.0;   ///< the same, asked for TileCorrection::DECODED
    IrisSlide::TileCorrection returned = IrisSlide::TileCorrection::DECODED;   ///< what read_tile said it returned
    bool formats_agree = true;   ///< a BGRA read held the same pixels as the RGB read, reordered
    std::filesystem::path log;
};

/// Encodes the single-plane source as @p encoding at @p precision into @p folder and reads each finest
/// tile back through read_tile as a caller does, asking for nothing but the tile.
RoundTrip round_trip(IrisSlide::Encoding encoding, IrisSlide::ModelPrecision precision, const std::filesystem::path& folder)
{
    const std::vector<std::uint8_t> source = source_rgba("src/grid_8x8/grid_8x8.dcm", 1);
    IrisSlide::EncoderDesc desc;
    desc.source = (goldens_folder() / "src/grid_8x8/grid_8x8.dcm").string();
    desc.destination = folder.string();
    desc.encoding = encoding;
    desc.quality = IrisSlide::QUALITY_DEFAULT;   // 90, the quality the pins were measured at, named since the encoder's own is 80
    if (encoding == IrisSlide::TILE_ENCODING_AV1) desc.subsampling = IrisSlide::SUBSAMPLE_420;   // AV1 tiles are 4:2:0 alone
    // RTM Encode_35: the goldens are the CPU tier's encodes; a device's AV1 encoder, the default where the machine has
    // one, writes other bytes.
    desc.tier = IrisSlide::EncodeTier::CPU;
    IrisSlide::EncoderCipher cipher;
    cipher.precision = precision;
    cipher.log_ssim = true;   // the pins hold the final SSIM (ScoreOnce_45.5: an option, off by default)
    IrisSlide::Encoder encoder;
    REQUIRE(IrisSlide::create_encoder(desc, cipher, encoder).succeeded());
    REQUIRE(IrisSlide::dispatch_encoder(encoder).succeeded());
    const IrisSlide::EncoderProgress progress = encoder_test::wait_for(encoder);
    INFO(progress.error);
    REQUIRE(progress.state == IrisSlide::EncoderState::DONE);
    RoundTrip trip {.log = std::filesystem::path(progress.file).replace_extension(".log")};

    const IrisSlide::Slide slide = IrisSlide::open_slide({.filePath = progress.file.string()});
    REQUIRE(slide);
    IrisSlide::SlideInfo info;
    REQUIRE(IrisSlide::get_slide_info(slide, info).succeeded());
    const auto finest = static_cast<std::uint32_t>(info.extent.layers.size() - 1);
    double error = 0.0, decoded_error = 0.0;
    for (std::uint32_t t = 0; t < GRID * GRID; ++t) {
        const IrisSlide::TileReadDesc desc {.slide = slide, .layer = finest, .tile = t, .format = Iris::FORMAT_R8G8B8};
        Iris::Buffer pixels, decoded, bgra;
        IrisSlide::TileReadInfo read, decoded_read, bgra_read;
        REQUIRE(IrisSlide::read_tile(desc, pixels, read).succeeded());
        REQUIRE(IrisSlide::read_tile({.slide = slide, .layer = finest, .tile = t, .format = Iris::FORMAT_R8G8B8,
                                      .correction = IrisSlide::TileCorrection::DECODED}, decoded, decoded_read).succeeded());
        REQUIRE(IrisSlide::read_tile({.slide = slide, .layer = finest, .tile = t, .format = Iris::FORMAT_B8G8R8A8}, bgra, bgra_read).succeeded());
        if (t == 0) trip.returned = read.correction;
        CHECK(decoded_read.correction == IrisSlide::TileCorrection::DECODED);
        const auto* tile = static_cast<const std::uint8_t*>(pixels->data());
        const auto* plain = static_cast<const std::uint8_t*>(decoded->data());
        const auto* reordered = static_cast<const std::uint8_t*>(bgra->data());
        const std::uint8_t* lossless = source.data() + std::size_t{t} * IrisSlide::TILE_BYTES;   // RGBA, the source's tile t
        for (std::size_t at = 0; at < RGB_TILE; ++at) {
            const double truth = double(lossless[(at / RGB) * IrisSlide::RGBA_BYTES + at % RGB]);
            error += (double(tile[at]) - truth) * (double(tile[at]) - truth);
            decoded_error += (double(plain[at]) - truth) * (double(plain[at]) - truth);
            if (reordered[(at / RGB) * IrisSlide::RGBA_BYTES + (RGB - 1 - at % RGB)] != tile[at]) trip.formats_agree = false;
        }
    }
    trip.read_psnr = psnr_of(error, std::size_t{GRID} * GRID * RGB_TILE);
    trip.decoded_psnr = psnr_of(decoded_error, std::size_t{GRID} * GRID * RGB_TILE);
    return trip;
}

/// Checks @p trip against the encoder's log and, for a cipher golden, the log against its pins: with
/// ONNX Runtime, read_tile returns the tile corrected by the slide's model and codebook, the encoder's
/// final score; without it, the tile as decoded, the encoder's decoded score.
void check_round_trip(const RoundTrip& trip, std::string_view golden, PinRule rule)
{
    const double logged_decoded = std::stod(log_value(trip.log, "decoded_psnr_db"));
    const double logged_model = std::stod(log_value(trip.log, "network_psnr_db"));
    const double logged_final = std::stod(log_value(trip.log, "final_psnr_db"));
    INFO("against the lossless source: read_tile " << trip.read_psnr << " dB; logged decoded " << logged_decoded << ", model " << logged_model
                                                    << ", final " << logged_final);
    CHECK(logged_model > logged_decoded + MIN_ROUND_TRIP_GAIN_DB);
    if (!golden.empty()) {
        const std::string key = std::string(golden) + "|";
        const auto pin = std::ranges::find_if(DECODE_GOLDEN_CIPHER_SCORES, [&key](std::string_view row) { return row.starts_with(key); });
        REQUIRE(pin != DECODE_GOLDEN_CIPHER_SCORES.end());
        std::string_view rest = std::string_view(*pin).substr(key.size());
        for (const std::string_view score : SCORE_KEYS) {
            const std::size_t bar = rest.find('|');
            INFO(score);
            const std::string logged = log_value(trip.log, score);
            const std::string pinned(rest.substr(0, bar));
            // The SSIM is ONNX Runtime's float32 graph's (ScoreOnce_45.5), within SSIM_AGREEMENT of its definition.
            const bool is_ssim = score == "final_ssim";
            const bool is_exact = (rule == PinRule::EXACT && !is_ssim) || score == "decoded_psnr_db";
            double tolerance = FP16_PIN_TOLERANCE_DB;
            if (is_ssim && rule == PinRule::EXACT) {
                tolerance = IrisSlide::Fidelity::SSIM_AGREEMENT;
            } else if (is_ssim) {
                tolerance = FP16_PIN_TOLERANCE_SSIM;
            }
            if (is_exact) CHECK(logged == pinned);
            else CHECK(std::abs(std::stod(logged) - std::stod(pinned)) <= tolerance);
            rest = bar == std::string_view::npos ? std::string_view() : rest.substr(bar + 1);
        }
    }
    CHECK(std::abs(trip.decoded_psnr - logged_decoded) < LOG_PRECISION_DB);   // DECODED asked for: the log's four decimals
    CHECK(trip.formats_agree);
#if IRIS_SLIDE_ONNX_RUNTIME
    CHECK(trip.returned == IrisSlide::TileCorrection::CIPHER);
    CHECK(std::abs(trip.read_psnr - logged_final) < ROUND_TRIP_TOLERANCE_DB);
#else
    CHECK(trip.returned == IrisSlide::TileCorrection::DECODED);
    CHECK(std::abs(trip.read_psnr - logged_decoded) < LOG_PRECISION_DB);
#endif
}
} // namespace

TEST_CASE("The AV1 cipher golden's encode, read back, scores against the lossless source as the encoder logged and pinned", "[.goldens][golden_cipher_trip_av1][Encode_20][Encode_24][Testing_05]")
{
    encoder_test::ScratchFolder folder("cipher_trip");
    check_round_trip(round_trip(IrisSlide::TILE_ENCODING_AV1, IrisSlide::ModelPrecision::MODEL_FP16, folder.path), "cipher/grid_8x8.av1.cpu.iris", PinRule::FP16_TOLERANCE);
}

TEST_CASE("The JPEG cipher golden's encode, read back, scores against the lossless source as the encoder logged and pinned", "[.goldens][golden_cipher_trip_jpeg][Encode_20][Encode_24][Testing_05]")
{
    encoder_test::ScratchFolder folder("cipher_trip");
    check_round_trip(round_trip(IrisSlide::TILE_ENCODING_JPEG, IrisSlide::ModelPrecision::MODEL_FP16, folder.path), "cipher/grid_8x8.jpeg.cpu.iris", PinRule::FP16_TOLERANCE);
}

TEST_CASE("The AV1 golden encoded with the quantized model, read back, scores against the lossless source as the encoder logged", "[.goldens][golden_cipher_trip_uint8][Encode_20][Encode_24][Testing_05]")
{
    encoder_test::ScratchFolder folder("cipher_trip");
    check_round_trip(round_trip(IrisSlide::TILE_ENCODING_AV1, IrisSlide::ModelPrecision::MODEL_UINT8, folder.path), "encode/grid_8x8.av1.uint8", PinRule::EXACT);
}

// RTM Api_04, Api_08
// Q25 (ReadTileCorrected_37.3): a Z-stack's model trains on its in-focus plane alone (D36) and the
// stack carries no codebook, so read_tile corrects its other planes only while the model lifts them
// (decided 2026-12-06): each plane of the 5-plane golden's encode, read corrected and read decoded, is
// scored against that plane's lossless pixels. Measured 2026-12-06 on macOS arm64: +2.08, +2.62,
// +1.70, +2.36 and +2.41 dB, planes 0 to 4.
TEST_CASE("Each focal plane of a Z-stack, read corrected by its model, scores above the plane as decoded against its lossless source", "[.goldens][golden_cipher_trip_z5][Encode_25][Testing_05]")
{
    encoder_test::ScratchFolder folder("cipher_trip_z5");
    const std::vector<std::uint8_t> source = source_rgba(SOURCE_Z5, STACK_PLANES);
    IrisSlide::EncoderDesc desc;
    desc.source = (goldens_folder() / SOURCE_Z5).string();
    desc.destination = folder.path.string();
    desc.encoding = IrisSlide::TILE_ENCODING_AV1;
    desc.quality = IrisSlide::QUALITY_DEFAULT;   // 90, the quality the planes were measured at
    desc.subsampling = IrisSlide::SUBSAMPLE_420;
    IrisSlide::Encoder encoder;
    REQUIRE(IrisSlide::create_encoder(desc, IrisSlide::EncoderCipher {}, encoder).succeeded());
    REQUIRE(IrisSlide::dispatch_encoder(encoder).succeeded());
    const IrisSlide::EncoderProgress progress = encoder_test::wait_for(encoder);
    INFO(progress.error);
    REQUIRE(progress.state == IrisSlide::EncoderState::DONE);
    const IrisSlide::Slide slide = IrisSlide::open_slide({.filePath = progress.file.string()});
    REQUIRE(slide);
    IrisSlide::SlideInfo info;
    REQUIRE(IrisSlide::get_slide_info(slide, info).succeeded());
    const auto finest = static_cast<std::uint32_t>(info.extent.layers.size() - 1);
    for (std::uint16_t plane = 0; plane < STACK_PLANES; ++plane) {
        double corrected_error = 0.0, decoded_error = 0.0;
        IrisSlide::TileCorrection returned = IrisSlide::TileCorrection::DECODED;
        for (std::uint32_t t = 0; t < GRID * GRID; ++t) {
            Iris::Buffer corrected, decoded;
            IrisSlide::TileReadInfo corrected_read, decoded_read;
            REQUIRE(IrisSlide::read_tile({.slide = slide, .layer = finest, .tile = t, .z_plane = plane, .format = Iris::FORMAT_R8G8B8},
                                         corrected, corrected_read).succeeded());
            REQUIRE(IrisSlide::read_tile({.slide = slide, .layer = finest, .tile = t, .z_plane = plane, .format = Iris::FORMAT_R8G8B8,
                                          .correction = IrisSlide::TileCorrection::DECODED}, decoded, decoded_read).succeeded());
            returned = corrected_read.correction;
            const auto* fixed = static_cast<const std::uint8_t*>(corrected->data());
            const auto* plain = static_cast<const std::uint8_t*>(decoded->data());
            // The source's tile t holds its planes one after another, each RGBA.
            const std::uint8_t* lossless = source.data() + (std::size_t{t} * STACK_PLANES + plane) * IrisSlide::TILE_BYTES;
            for (std::size_t at = 0; at < RGB_TILE; ++at) {
                const double truth = double(lossless[(at / RGB) * IrisSlide::RGBA_BYTES + at % RGB]);
                corrected_error += (double(fixed[at]) - truth) * (double(fixed[at]) - truth);
                decoded_error += (double(plain[at]) - truth) * (double(plain[at]) - truth);
            }
        }
        const std::size_t values = std::size_t{GRID} * GRID * RGB_TILE;
        const double corrected_psnr = psnr_of(corrected_error, values), decoded_psnr = psnr_of(decoded_error, values);
        std::printf("plane %u: read as %s %.4f dB, decoded %.4f dB, gain %+.4f dB\n", unsigned(plane),
                    returned == IrisSlide::TileCorrection::CIPHER ? "corrected" : "decoded", corrected_psnr, decoded_psnr,
                    corrected_psnr - decoded_psnr);
        INFO("plane " << plane << ": corrected " << corrected_psnr << " dB, decoded " << decoded_psnr << " dB");
#if IRIS_SLIDE_ONNX_RUNTIME
        CHECK(returned == IrisSlide::TileCorrection::CIPHER);
        CHECK(corrected_psnr > decoded_psnr + MIN_ROUND_TRIP_GAIN_DB);
#else
        CHECK(returned == IrisSlide::TileCorrection::DECODED);
        CHECK(std::abs(corrected_psnr - decoded_psnr) < LOG_PRECISION_DB);
#endif
    }
}

TEST_CASE("The goldens' hash is SHA-256: NIST's examples give their published digests", "[Testing_05]")
{
    const auto digest = [](std::string_view text, std::size_t repeat = 1) {
        sha256_test::Sha256 hash;
        for (std::size_t i = 0; i < repeat; ++i) hash.update({reinterpret_cast<const std::uint8_t*>(text.data()), text.size()});
        return hash.hex();
    };
    // FIPS 180-4's examples (NIST, "SHA-256" example values, Cryptographic Standards and Guidelines).
    CHECK(digest("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(digest("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(digest("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    CHECK(digest("a", 1000000) == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}
