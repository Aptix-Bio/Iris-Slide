// RTM Testing_05
// DecodeGoldens_30: the hosted decode goldens (tests/decode_goldens.cmake) read on every cell. Each
// tile of each golden slide is decoded, JPEG through Iris-Slide's own read path and AV1 by dav1d,
// and compared with the pixels the encoder's DICOM source reads from the golden's lossless source.
//
// Every decode is hashed and compared with its pin (tests/decode_goldens_pins.cmake,
// DECODE_GOLDEN_PIXELS), one value for every cell: the sources' pixels as their DICOM source reads
// them (the forward path's input) and each layer of each golden as it decodes (the backward path).
// A value with no pin fails naming the row to pin, so a pin is always taken from a run.
//
// The pixels are checked too, so a failed hash says where and how far: the goldens are tissue, so
// a decoder that diverges shows, and every check names a decoy it must beat, so a tile in the wrong
// place or a plane out of Z order fails even when its pixels are good.
// - Full resolution: each tile within TOP_FLOOR_DB of its own source tile, and nearer it than any
//   neighbour's or than the tile at its transposed position.
// - Every layer of a Z-stack: frame k nearer plane k than any other plane, frame 0 the key frame
//   and every later frame an inter frame, BT.601 at full range.
// - Lower layers: each tile nearer a box reduction of its own position and plane than of a
//   neighbour's. The encoder's Mitchell-Netravali kernel keeps more detail than a box, so the two
//   differ at every edge (25-28 dB measured on these goldens); the floor there is loose and the
//   decoys do the placing.
//
// Hidden from the default run ([.goldens]) and registered as the `decode_goldens` test, which
// needs the `decode_goldens_fetch` test's folder (tests/CMakeLists.txt).
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "IrisBuffer.hpp"
#include "IrisFileExtension.hpp"
#include "IrisSlideCore.hpp"
#include "IrisSlideSource.hpp"
#include "dav1d_support.hpp"
#include "decode_goldens_pins.hpp"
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
// JFIF's YCbCr to RGB (BT.601 at full range), the colour D22 writes AV1 tiles in.
constexpr double CR_TO_R = 1.402, CB_TO_G = 0.344136, CR_TO_G = 0.714136, CB_TO_B = 1.772;
constexpr double CHROMA_ZERO = 128.0;
constexpr int FULL_RANGE = 1;                    // dav1d's color_range for full range
constexpr std::uint8_t WHITE = 0xFF;             // a derived layer's padding past the slide (D15)
constexpr int BLOCK = 3, CENTRE = BLOCK * BLOCK / 2;   // a tile's 3 x 3 neighbourhood and its own place in it

struct Golden {
    const char*          slide;     // under the goldens folder
    const char*          source;    // the lossless source it was encoded from
    Iris::File::Encoding encoding;
    std::uint32_t        planes;
    std::size_t          layers;    // layer step 2: 8, 4, 2, 1 tiles across; step 4: 8, 2, 1
};
constexpr std::array GOLDENS {
    Golden {"iris/grid_8x8.jpeg.iris",         "src/grid_8x8/grid_8x8.dcm",       Iris::File::TILE_ENCODING_JPEG, 1, 4},
    Golden {"iris/grid_8x8.av1.iris",          "src/grid_8x8/grid_8x8.dcm",       Iris::File::TILE_ENCODING_AV1,  1, 4},
    Golden {"iris/grid_8x8_z5.av1.iris",       "src/grid_8x8_z5/grid_8x8_z5.dcm", Iris::File::TILE_ENCODING_AV1,  5, 4},
    Golden {"iris/step4/grid_8x8.jpeg.iris",   "src/grid_8x8/grid_8x8.dcm",       Iris::File::TILE_ENCODING_JPEG, 1, 3},
    Golden {"iris/step4/grid_8x8.av1.iris",    "src/grid_8x8/grid_8x8.dcm",       Iris::File::TILE_ENCODING_AV1,  1, 3},
    Golden {"iris/step4/grid_8x8_z5.av1.iris", "src/grid_8x8_z5/grid_8x8_z5.dcm", Iris::File::TILE_ENCODING_AV1,  5, 3},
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

/// Checks @p sha256, the hash of @p path's layer @p layer, against its pin; with no pin, fails
/// naming the row tests/decode_goldens_pins.cmake needs.
void check_pin(std::string_view path, std::size_t layer, const std::string& sha256)
{
    const std::string row = std::string(path) + "|" + std::to_string(layer) + "|";
    const auto pin = std::find_if(DECODE_GOLDEN_PIXELS.begin(), DECODE_GOLDEN_PIXELS.end(),
                                  [&row](std::string_view p) { return p.starts_with(row); });
    if (pin == DECODE_GOLDEN_PIXELS.end()) {
        FAIL_CHECK("no pin in DECODE_GOLDEN_PIXELS for this decode: \"" << row << sha256 << "\"");
        return;
    }
    INFO("decoded: \"" << row << sha256 << "\"");
    CHECK(pin->substr(row.size()) == sha256);
}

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

/// @p path's pixels as the encoder's DICOM source reads them; what it read is hashed and checked
/// against its pin.
SourcePixels source_pixels(const std::filesystem::path& folder, std::string_view path, std::uint32_t planes)
{
    const auto source = IrisSlide::open_source(folder / path);
    REQUIRE(source->planes() == planes);
    REQUIRE(source->size().width == FULL);
    REQUIRE(source->size().height == FULL);
    sha256_test::Sha256 hash;
    std::vector<std::uint8_t> rgba(planes * SIDE * SIDE * IrisSlide::RGBA_BYTES);
    SourcePixels out(std::size_t{planes} * GRID * GRID * RGB_TILE);
    for (std::uint32_t t = 0; t < GRID * GRID; ++t) {
        source->read_tile(t % GRID, t / GRID, rgba);
        hash.update(rgba);
        copy_tile(rgba, planes, t, out);
    }
    check_pin(path, 0, hash.hex());
    return out;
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
        const std::size_t chroma = (i / SIDE / 2) * dav1d_test::CHROMA_SIDE + (i % SIDE) / 2;
        const double luma = plane.luma[i], cb = plane.cb[chroma] - CHROMA_ZERO, cr = plane.cr[chroma] - CHROMA_ZERO;
        out[i * RGB + 0] = clamped(luma + CR_TO_R * cr);
        out[i * RGB + 1] = clamped(luma - CB_TO_G * cb - CR_TO_G * cr);
        out[i * RGB + 2] = clamped(luma + CB_TO_B * cb);
    }
    return out;
}

/// Every plane of one tile as RGB: JPEG through IrisSlide::read_slide_tile, AV1 by dav1d; what
/// the decoder gave (JPEG's RGB, each AV1 frame's Y, Cb and Cr) is added to @p hash.
std::vector<std::vector<std::uint8_t>> decoded_tile(const Golden& golden, const IrisSlide::Slide& slide, const Iris::File::Parser& parser,
                                                    std::uint32_t layer, std::uint32_t tile, sha256_test::Sha256& hash)
{
    std::span<const Iris::BYTE> stream;
    REQUIRE(parser.tile(layer, tile, stream).succeeded());
    REQUIRE_FALSE(stream.empty());
    std::uint16_t planes = 0;
    REQUIRE(parser.tile_planes(layer, tile, planes).succeeded());
    REQUIRE(planes == golden.planes);
    std::vector<std::vector<std::uint8_t>> out;
    if (golden.encoding == Iris::File::TILE_ENCODING_JPEG) {
        const Iris::Buffer read = IrisSlide::read_slide_tile({.slide = slide, .layerIndex = layer, .tileIndex = tile,
                                                              .desiredFormat = Iris::FORMAT_R8G8B8});
        REQUIRE(read);
        REQUIRE(read->size() == RGB_TILE);
        const auto* pixels = static_cast<const std::uint8_t*>(read->data());
        out.emplace_back(pixels, pixels + RGB_TILE);
        hash.update(out.back());
        return out;
    }
    const auto frames = dav1d_test::decode({reinterpret_cast<const std::uint8_t*>(stream.data()), stream.size()});
    REQUIRE(frames.size() == golden.planes);
    for (std::size_t k = 0; k < frames.size(); ++k) {
        const auto& frame = frames[k];
        INFO("frame " << k);
        REQUIRE(frame.layout == DAV1D_PIXEL_LAYOUT_I420);
        REQUIRE(frame.sequence.mtrx == DAV1D_MC_BT601);
        REQUIRE(frame.sequence.color_range == FULL_RANGE);
        REQUIRE(frame.frame_type == (k == 0 ? DAV1D_FRAME_TYPE_KEY : DAV1D_FRAME_TYPE_INTER));
        hash.update(frame.luma);
        hash.update(frame.cb);
        hash.update(frame.cr);
        out.push_back(rgb_of(frame));
    }
    return out;
}

/// The tiles a misplaced tile @p t would most likely be: its neighbours and its transpose.
std::vector<std::uint32_t> decoy_tiles(std::uint32_t t, std::uint32_t across)
{
    const int x = int(t % across), y = int(t / across), n = int(across);
    std::vector<std::uint32_t> out;
    for (int d = 0; d < BLOCK * BLOCK; ++d) {
        const int nx = x + d % BLOCK - 1, ny = y + d / BLOCK - 1;
        if (d != CENTRE && nx >= 0 && ny >= 0 && nx < n && ny < n) out.push_back(std::uint32_t(ny * n + nx));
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

/// Every layer and tile of @p golden decoded, checked and hashed against its pins.
void check_slide(const Golden& golden, const std::filesystem::path& folder, const SourcePixels& source)
{
    Iris::File::Parser parser;
    REQUIRE(Iris::File::create_parser({.filepath = folder / golden.slide}, parser).succeeded());
    REQUIRE(parser.validate_file_structure().succeeded());
    const Iris::File::Abstraction::File* file = nullptr;
    REQUIRE(parser.abstraction(file).succeeded());
    const auto& table = file->tileTable;
    REQUIRE(table.encoding == golden.encoding);
    REQUIRE(table.extent.layers.size() == golden.layers);
    const IrisSlide::Slide slide = IrisSlide::open_slide({.filePath = (folder / golden.slide).string()});
    REQUIRE(slide);
    const auto& top = table.extent.layers.back();
    REQUIRE(top.xTiles == GRID);
    REQUIRE(top.yTiles == GRID);
    for (std::size_t layer = 0; layer < golden.layers; ++layer) {
        const auto& extent = table.extent.layers[layer];
        REQUIRE(table.planes[layer] == golden.planes);
        const LayerView view {.source = source, .side = std::size_t(std::lround(double(FULL) * extent.scale / top.scale)),
                              .across = extent.xTiles, .top = layer + 1 == golden.layers};
        sha256_test::Sha256 hash;
        for (std::uint32_t t = 0; t < extent.xTiles * extent.yTiles; ++t) {
            INFO("layer " << layer << ", tile " << t);
            check_tile(view, decoded_tile(golden, slide, parser, std::uint32_t(layer), t, hash), t);
        }
        check_pin(golden.slide, layer, hash.hex());
    }
}
} // namespace

TEST_CASE("Every decode golden decodes to its pinned pixels, each tile in place and in Z order", "[.goldens][Testing_05]")
{
    const std::filesystem::path folder = goldens_folder();
    SourcePixels single, stack;   // read once each, shared by the slides made from them
    for (const Golden& golden : GOLDENS) {
        INFO(golden.slide);
        auto& source = golden.planes == 1 ? single : stack;
        if (source.empty()) source = source_pixels(folder, golden.source, golden.planes);
        check_slide(golden, folder, source);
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
