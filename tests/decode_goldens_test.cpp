// RTM Testing_05
// DecodeGoldens_30: the hosted decode goldens (tests/decode_goldens.cmake) read on every cell. Each
// tile of each golden slide is decoded, JPEG through Iris-Slide's own read path and AV1 by dav1d,
// and compared with the pixels the encoder's DICOM source reads from the golden's lossless source.
// The goldens are tissue, so a decoder that diverges shows; every check also names a decoy it must
// beat, so a tile in the wrong place or a plane out of Z order fails even when its pixels are good:
//
// - full resolution: each tile within TOP_FLOOR_DB of its own source tile, and nearer it than any
//   neighbour's or than the tile at its transposed position;
// - every layer of a Z-stack: frame k nearer plane k than any other plane, frame 0 the key frame
//   and every later frame an inter frame, BT.601 at full range;
// - lower layers: each tile nearer a box reduction of its own position and plane than of a
//   neighbour's. The encoder reduces with Mitchell-Netravali, not a box, so the floor there is
//   loose (25-28 dB measured on these goldens) and the decoys do the placing.
//
// Hidden from the default run ([.goldens]) and registered as the `decode_goldens` test, which
// needs the `decode_goldens_fetch` test's folder (tests/CMakeLists.txt).
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "IrisBuffer.hpp"
#include "IrisFileExtension.hpp"
#include "IrisSlideCore.hpp"
#include "IrisSlideSource.hpp"
#include "dav1d_support.hpp"

namespace {
constexpr std::size_t SIDE = IrisSlide::RECUT_TILE;
constexpr std::size_t RGB = 3;
constexpr std::size_t RGB_TILE = SIDE * SIDE * RGB;
constexpr std::uint32_t GRID = 8;                // tiles across and down at full resolution
constexpr std::size_t FULL = GRID * SIDE;        // 2048 pixels
constexpr double TOP_FLOOR_DB = 33.0;            // measured 35.2 (JPEG) and 36.3 (AV1) worst on these goldens
constexpr double LOWER_FLOOR_DB = 22.0;          // against a box reduction; measured 25-28 dB worst

struct Golden {
    const char*        slide;     // under the goldens folder
    const char*        source;    // the lossless source it was encoded from
    Iris::File::Encoding encoding;
    std::uint32_t      planes;
    std::size_t        layers;    // layer step 2: 8, 4, 2, 1 tiles across; step 4: 8, 2, 1
};
constexpr std::array GOLDENS {
    Golden {"iris/grid_8x8.jpeg.iris",       "src/grid_8x8/grid_8x8.dcm",       Iris::File::TILE_ENCODING_JPEG, 1, 4},
    Golden {"iris/grid_8x8.av1.iris",        "src/grid_8x8/grid_8x8.dcm",       Iris::File::TILE_ENCODING_AV1,  1, 4},
    Golden {"iris/grid_8x8_z5.av1.iris",     "src/grid_8x8_z5/grid_8x8_z5.dcm", Iris::File::TILE_ENCODING_AV1,  5, 4},
    Golden {"iris/step4/grid_8x8.jpeg.iris", "src/grid_8x8/grid_8x8.dcm",       Iris::File::TILE_ENCODING_JPEG, 1, 3},
    Golden {"iris/step4/grid_8x8.av1.iris",  "src/grid_8x8/grid_8x8.dcm",       Iris::File::TILE_ENCODING_AV1,  1, 3},
    Golden {"iris/step4/grid_8x8_z5.av1.iris", "src/grid_8x8_z5/grid_8x8_z5.dcm", Iris::File::TILE_ENCODING_AV1, 5, 3},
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

/// Every plane of the full-resolution layer as RGB, plane-major, then tile-major in row order, as
/// the encoder's DICOM source reads it from the lossless source.
std::vector<std::uint8_t> source_pixels(const std::filesystem::path& path, std::uint32_t planes)
{
    const auto source = IrisSlide::open_source(path);
    REQUIRE(source->planes() == planes);
    REQUIRE(source->size().width == FULL);
    REQUIRE(source->size().height == FULL);
    std::vector<std::uint8_t> rgba(planes * SIDE * SIDE * IrisSlide::RGBA_BYTES);
    std::vector<std::uint8_t> out(std::size_t{planes} * GRID * GRID * RGB_TILE);
    for (std::uint32_t t = 0; t < GRID * GRID; ++t) {
        source->read_tile(t % GRID, t / GRID, rgba);
        for (std::uint32_t p = 0; p < planes; ++p)
            for (std::size_t i = 0; i < SIDE * SIDE; ++i)
                for (std::size_t c = 0; c < RGB; ++c)
                    out[((std::size_t{p} * GRID * GRID + t) * SIDE * SIDE + i) * RGB + c] =
                        rgba[(std::size_t{p} * SIDE * SIDE + i) * IrisSlide::RGBA_BYTES + c];
    }
    return out;
}

/// Full-resolution tile @p t of plane @p p.
std::vector<std::uint8_t> source_tile(const std::vector<std::uint8_t>& source, std::uint32_t p, std::uint32_t t)
{
    const auto first = source.begin() + std::ptrdiff_t((std::size_t{p} * GRID * GRID + t) * RGB_TILE);
    return {first, first + std::ptrdiff_t(RGB_TILE)};
}

/// The full-resolution source pixel (x, y) of plane p, channel c.
std::uint8_t at(const std::vector<std::uint8_t>& source, std::uint32_t p, std::size_t x, std::size_t y, std::size_t c)
{
    const std::size_t tile = (y / SIDE) * GRID + x / SIDE;
    return source[((std::size_t{p} * GRID * GRID + tile) * SIDE * SIDE + (y % SIDE) * SIDE + x % SIDE) * RGB + c];
}

/// Tile (tx, ty) of a layer whose full side is @p side pixels: plane p box-reduced by FULL / side;
/// @p valid receives how many pixels across and down lie inside the layer (the rest is padding).
std::vector<std::uint8_t> reduced(const std::vector<std::uint8_t>& source, std::uint32_t p, std::size_t side,
                                  std::size_t tx, std::size_t ty, std::size_t& valid)
{
    const std::size_t factor = FULL / side;
    valid = std::min(SIDE, side - std::min(side, tx * SIDE));
    std::vector<std::uint8_t> out(RGB_TILE, 0xFF);
    for (std::size_t y = 0; y < valid; ++y)
        for (std::size_t x = 0; x < valid; ++x)
            for (std::size_t c = 0; c < RGB; ++c) {
                unsigned sum = 0;
                for (std::size_t dy = 0; dy < factor; ++dy)
                    for (std::size_t dx = 0; dx < factor; ++dx)
                        sum += at(source, p, (tx * SIDE + x) * factor + dx, (ty * SIDE + y) * factor + dy, c);
                out[(y * SIDE + x) * RGB + c] = static_cast<std::uint8_t>(sum / (factor * factor));
            }
    return out;
}

/// PSNR over the top-left @p valid x @p valid pixels of two RGB tiles.
double psnr(std::span<const std::uint8_t> a, std::span<const std::uint8_t> b, std::size_t valid = SIDE)
{
    double squared = 0;
    for (std::size_t y = 0; y < valid; ++y)
        for (std::size_t i = y * SIDE * RGB; i < (y * SIDE + valid) * RGB; ++i)
            squared += (double(a[i]) - double(b[i])) * (double(a[i]) - double(b[i]));
    const double count = double(valid * valid * RGB);
    return squared == 0 ? 99.0 : 10.0 * std::log10(255.0 * 255.0 * count / squared);
}

std::uint8_t clamped(double v) { return static_cast<std::uint8_t>(std::clamp(std::lround(v), 0L, 255L)); }
/// A 4:2:0 plane as RGB at BT.601 full range (JFIF's equations), the colour D22 writes;
/// each chroma sample covering its 2 x 2 pixels.
std::vector<std::uint8_t> rgb_of(const dav1d_test::DecodedPlane& plane)
{
    std::vector<std::uint8_t> out(RGB_TILE);
    for (std::size_t y = 0; y < SIDE; ++y)
        for (std::size_t x = 0; x < SIDE; ++x) {
            const std::size_t chroma = (y / 2) * dav1d_test::CHROMA_SIDE + x / 2;
            const double luma = plane.luma[y * SIDE + x], cb = plane.cb[chroma] - 128.0, cr = plane.cr[chroma] - 128.0;
            std::uint8_t* px = &out[(y * SIDE + x) * RGB];
            px[0] = clamped(luma + 1.402 * cr);
            px[1] = clamped(luma - 0.344136 * cb - 0.714136 * cr);
            px[2] = clamped(luma + 1.772 * cb);
        }
    return out;
}

/// Every plane of one tile as RGB: JPEG through IrisSlide::read_slide_tile, AV1 by dav1d.
std::vector<std::vector<std::uint8_t>> decoded_tile(const Golden& golden, const IrisSlide::Slide& slide,
                                                    const Iris::File::Parser& parser, std::uint32_t layer, std::uint32_t tile)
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
        return out;
    }
    const auto frames = dav1d_test::decode({reinterpret_cast<const std::uint8_t*>(stream.data()), stream.size()});
    REQUIRE(frames.size() == golden.planes);
    for (std::size_t k = 0; k < frames.size(); ++k) {
        const auto& frame = frames[k];
        INFO("frame " << k);
        REQUIRE(frame.layout == DAV1D_PIXEL_LAYOUT_I420);
        REQUIRE(frame.sequence.mtrx == DAV1D_MC_BT601);
        REQUIRE(frame.sequence.color_range == 1);
        REQUIRE(frame.frame_type == (k == 0 ? DAV1D_FRAME_TYPE_KEY : DAV1D_FRAME_TYPE_INTER));
        out.push_back(rgb_of(frame));
    }
    return out;
}

/// The tiles a misplaced tile at (x, y) would most likely be: its neighbours and its transpose.
std::vector<std::uint32_t> decoys(std::uint32_t x, std::uint32_t y, std::uint32_t across, std::uint32_t down)
{
    std::vector<std::uint32_t> out;
    for (int dy = -1; dy <= 1; ++dy)
        for (int dx = -1; dx <= 1; ++dx) {
            const int nx = int(x) + dx, ny = int(y) + dy;
            if ((dx || dy) && nx >= 0 && ny >= 0 && nx < int(across) && ny < int(down))
                out.push_back(std::uint32_t(ny) * across + std::uint32_t(nx));
        }
    if (x != y && y < across && x < down) out.push_back(x * across + y);
    return out;
}
} // namespace

TEST_CASE("Every tile of every decode golden decodes to its own source tile, in place and in Z order", "[.goldens][Testing_05]")
{
    const std::filesystem::path folder = goldens_folder();
    std::vector<std::uint8_t> single, stack;   // read once each, shared by the slides made from them
    for (const Golden& golden : GOLDENS) {
        INFO(golden.slide);
        auto& source = golden.planes == 1 ? single : stack;
        if (source.empty()) source = source_pixels(folder / golden.source, golden.planes);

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

        const std::size_t top = golden.layers - 1;
        for (std::size_t layer = 0; layer < golden.layers; ++layer) {
            const auto& extent = table.extent.layers[layer];
            REQUIRE(table.planes[layer] == golden.planes);
            const std::size_t side = (layer == top) ? FULL
                : static_cast<std::size_t>(std::lround(double(FULL) * extent.scale / table.extent.layers[top].scale));
            if (layer == top) {
                REQUIRE(extent.xTiles == GRID);
                REQUIRE(extent.yTiles == GRID);
            }
            for (std::uint32_t t = 0; t < extent.xTiles * extent.yTiles; ++t) {
                const std::uint32_t x = t % extent.xTiles, y = t / extent.xTiles;
                INFO("layer " << layer << ", tile " << t);
                const auto planes = decoded_tile(golden, slide, parser, std::uint32_t(layer), t);
                for (std::uint32_t k = 0; k < golden.planes; ++k) {
                    INFO("plane " << k);
                    std::size_t valid = SIDE;
                    const auto own = layer == top ? source_tile(source, k, t) : reduced(source, k, side, x, y, valid);
                    const double db = psnr(planes[k], own, valid);
                    CHECK(db >= (layer == top ? TOP_FLOOR_DB : LOWER_FLOOR_DB));
                    for (const std::uint32_t other : decoys(x, y, extent.xTiles, extent.yTiles)) {
                        std::size_t other_valid = SIDE;
                        const auto decoy = layer == top ? source_tile(source, k, other)
                                                        : reduced(source, k, side, other % extent.xTiles, other / extent.xTiles, other_valid);
                        INFO("decoy tile " << other);
                        CHECK(psnr(planes[k], decoy, std::min(valid, other_valid)) < db);
                    }
                    for (std::uint32_t q = 0; q < golden.planes; ++q) {
                        if (q == k) continue;
                        std::size_t q_valid = SIDE;
                        const auto decoy = layer == top ? source_tile(source, q, t) : reduced(source, q, side, x, y, q_valid);
                        INFO("decoy plane " << q);
                        CHECK(psnr(planes[k], decoy, valid) < db);
                    }
                }
            }
        }
    }
}
