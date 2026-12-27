// Copyright (c) 2026 Aptix Bio
//
// RTM Encode_12, Encode_13
// Av1TileEncode_27 (ARCHITECTURE D9, D22, D24): a tile's focal planes as one bare AV1 stream,
// read back by dav1d. A Z-stack is emulated in the test: an in-focus plane and blurred planes
// either side of it, in Z order (-3, -2, -1, in focus, +1, +2, +3), the order Q24 gives, as a
// multi-plane source will hand them to the encoder.
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <memory>
#include <random>
#include <thread>
#include <cstdint>
#include <cstring>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <dav1d/dav1d.h>

#include "IrisBuffer.hpp"
#include "IrisSlideAv1Tiles.hpp"
#include "IrisSlideEncoder.hpp"
#include "IrisSlideEncoderOptions.hpp"
#include "IrisFileExtension.hpp"
#include "dav1d_support.hpp"
#include "encoder_test_support.hpp"
#include "IrisSlideEncoderCipher.hpp"
#if IRIS_SLIDE_VIDEO_EXT
#include <future>
#include "video-ext/IrisSlideVideoAv1Tiles.hpp"
#endif

/// EncoderTakesNetwork_32.5: an encode trains the slide's model by default; the cases here are not
/// about it.
static const IrisSlide::EncoderCipher NO_CIPHER {.model = IrisSlide::EncoderModel::MODEL_NONE};

using Catch::Matchers::ContainsSubstring;
using encoder_test::ScratchFolder;
using encoder_test::wait_for;
using dav1d_test::DecodedPlane;
using dav1d_test::decode;

namespace {
constexpr std::size_t SIDE = IrisSlide::RECUT_TILE;
constexpr std::size_t RGBA = IrisSlide::RGBA_BYTES;
constexpr std::uint32_t QUALITY = 90;
constexpr double LUMA_PSNR_FLOOR_DB = 35.0;     // quality 90 on a smooth pattern
constexpr std::size_t Z_PLANES_EACH_SIDE = 3;   // seven planes, as a scanner's Z-stack might hold
using IrisSlide::ObuType;   // the OBU vocabulary the vulkan tier writes with (IrisSlideAv1Tiles.hpp)
// dav1d's sequence-header values for 8-bit (hbd 0) and full range (color_range 1).
constexpr int EIGHT_BIT = 0, FULL_RANGE = 1;

/// A smooth tile with fine texture, as a stained slide's in-focus plane might look.
std::vector<std::uint8_t> in_focus_tile()
{
    std::vector<std::uint8_t> rgba(SIDE * SIDE * RGBA);
    for (std::size_t y = 0; y < SIDE; ++y)
        for (std::size_t x = 0; x < SIDE; ++x) {
            auto* px = &rgba[(y * SIDE + x) * RGBA];
            px[0] = static_cast<std::uint8_t>(64 + (x / 16 + y / 32) % 128 + ((x ^ y) & 7));
            px[1] = static_cast<std::uint8_t>(32 + (y * 3 / 64) % 160);
            px[2] = static_cast<std::uint8_t>(96 + (x * 5 / 128) % 96);
            px[3] = 0xFF;
        }
    return rgba;
}
/// The k-th of 2·radius + 1 samples centered on @p i, clamped to the tile.
std::size_t window_sample(std::size_t i, std::size_t k, std::size_t radius)
{
    if (i + k < radius) return 0;
    return std::min(SIDE - 1, i + k - radius);
}
/// @p tile box-blurred over (2·radius + 1) pixels along x (an above-focus plane) or y (below),
/// edges clamped, so each plane differs from the next by a little more defocus.
std::vector<std::uint8_t> defocused(const std::vector<std::uint8_t>& tile, std::size_t radius, bool along_x)
{
    std::vector<std::uint8_t> out(tile.size());
    for (std::size_t pixel = 0; pixel < SIDE * SIDE; ++pixel) {
        const std::size_t x = pixel % SIDE, y = pixel / SIDE;
        for (std::size_t c = 0; c < RGBA; ++c) {
            std::uint32_t sum = 0;
            for (std::size_t k = 0; k <= 2 * radius; ++k) {
                const std::size_t sx = along_x ? window_sample(x, k, radius) : x;
                const std::size_t sy = along_x ? y : window_sample(y, k, radius);
                sum += tile[(sy * SIDE + sx) * RGBA + c];
            }
            out[pixel * RGBA + c] = static_cast<std::uint8_t>(sum / (2 * radius + 1));
        }
    }
    return out;
}
/// The emulated Z-stack in Z order: -3, -2, -1 (blurred along y), in focus, +1, +2, +3 (along x).
std::vector<std::vector<std::uint8_t>> z_stack()
{
    const auto in_focus = in_focus_tile();
    std::vector<std::vector<std::uint8_t>> planes;
    for (std::size_t step = Z_PLANES_EACH_SIDE; step >= 1; --step) planes.push_back(defocused(in_focus, step, false));
    planes.push_back(in_focus);
    for (std::size_t step = 1; step <= Z_PLANES_EACH_SIDE; ++step) planes.push_back(defocused(in_focus, step, true));
    return planes;
}
std::vector<std::span<const std::uint8_t>> spans_of(const std::vector<std::vector<std::uint8_t>>& planes)
{
    return {planes.begin(), planes.end()};
}

/// One OBU as the stream holds it (AV1 specification 5.3).
struct Obu {
    ObuType type;
    bool    has_size_field;
};
/// The stream's OBUs in order; throws on an OBU without a size field, which this walk cannot step over.
std::vector<Obu> obus_of(std::span<const std::uint8_t> stream)
{
    std::vector<Obu> out;
    std::size_t at = 0;
    while (at < stream.size()) {
        const std::uint8_t header = stream[at++];
        const Obu obu {.type = IrisSlide::obu_type_of(header), .has_size_field = (header & IrisSlide::OBU_HAS_SIZE_FIELD) != 0};
        out.push_back(obu);
        if (header & IrisSlide::OBU_EXTENSION_FLAG) ++at;
        if (!obu.has_size_field) throw std::runtime_error("an OBU without a size field at byte " + std::to_string(at - 1));
        std::uint64_t size = 0;
        for (int shift = 0;; shift += 7) {   // leb128 (AV1 specification 4.10.5)
            if (at >= stream.size()) throw std::runtime_error("an OBU size runs past the stream's end");
            const std::uint8_t byte = stream[at++];
            size |= std::uint64_t{byte & ~IrisSlide::LEB128_MORE & 0xFFu} << shift;
            if ((byte & IrisSlide::LEB128_MORE) == 0) break;
        }
        at += size;
    }
    return out;
}

double luma_psnr(std::span<const std::uint8_t> a, std::span<const std::uint8_t> b)
{
    double squared = 0;
    for (std::size_t i = 0; i < SIDE * SIDE; ++i) squared += (double(a[i]) - double(b[i])) * (double(a[i]) - double(b[i]));
    return encoder_test::psnr_db(squared, double(SIDE * SIDE));
}

/// A slide whose every tile is the in-focus pattern shifted by its position, white past its
/// extent; with several planes, plane p is that tile raised by p · PLANE_LIFT, so each plane is
/// told apart.
constexpr std::uint8_t PLANE_LIFT = 12;
class StackSource final : public IrisSlide::Source {
public:
    StackSource(IrisSlide::LayerSize size, std::uint32_t planes) : _size(size), _planes(planes) {}
    IrisSlide::LayerSize size() const noexcept override { return _size; }
    const IrisSlide::SourceMeasurements& measurements() const noexcept override { return _measurements; }
    std::uint32_t planes() const noexcept override { return _planes; }
    std::uint64_t read_scratch_bytes() const noexcept override { return 0; }
    void read_tile(std::uint32_t x, std::uint32_t y, std::span<std::uint8_t> rgba) override
    {
        const auto pattern = in_focus_tile();
        if (rgba.size() != _planes * pattern.size())
            throw std::invalid_argument("a tile of " + std::to_string(_planes) + " planes takes " +
                                        std::to_string(_planes * pattern.size()) + " bytes; " + std::to_string(rgba.size()) + " were given");
        for (std::uint32_t plane = 0; plane < _planes; ++plane)
            for (std::size_t i = 0; i < pattern.size(); ++i) {
                const std::size_t pixel = i / RGBA, gx = std::size_t{x} * SIDE + pixel % SIDE, gy = std::size_t{y} * SIDE + pixel / SIDE;
                const bool inside = gx < _size.width && gy < _size.height;
                rgba[plane * pattern.size() + i] = inside ? static_cast<std::uint8_t>(pattern[i] + x + y + plane * PLANE_LIFT) : 0xFF;
            }
    }
private:
    IrisSlide::LayerSize _size;
    std::uint32_t _planes;
    IrisSlide::SourceMeasurements _measurements {.microns_per_pixel = 0.25, .magnification = 40.0, .microns_between_planes = 1.0};
};

constexpr IrisSlide::LayerSize SLIDE {.width = 600, .height = 520};   // 3 x 3 tiles, then 2 x 2, then 1

/// Encodes a StackSource of @p planes into @p folder in @p encoding at @p effort, its subsampling
/// the encoding's default; the created encoder's Result, and its last progress when created.
Iris::Result encode_stack(const ScratchFolder& folder, std::uint32_t planes, IrisSlide::Encoding encoding,
                          IrisSlide::EncoderProgress& progress, IrisSlide::Effort effort = IrisSlide::EFFORT_DEFAULT,
                          IrisSlide::LayerSize size = SLIDE, std::uint64_t budget = IrisSlide::MEMORY_BUDGET_DEFAULT,
                          std::uint32_t concurrency = std::thread::hardware_concurrency(),
                          IrisSlide::PressureProbe probe = IrisSlide::memory_pressure, std::uint32_t layer_step = 2)
{
    IrisSlide::EncoderDesc desc {.source = folder.path / "stack.dcm", .destination = folder.path,
                                 .memory_budget = budget, .concurrency = concurrency, .layer_step = layer_step};
    desc.encoding = encoding;
    desc.subsampling = IrisSlide::default_subsampling(encoding);
    desc.effort = effort;
    IrisSlide::Encoder encoder;
    const auto created = IrisSlide::create_encoder(desc, NO_CIPHER, std::make_unique<StackSource>(size, planes), encoder, probe);
    if (created.failed()) return created;
    REQUIRE(IrisSlide::dispatch_encoder(encoder).succeeded());
    progress = wait_for(encoder);
    return created;
}
/// A system under memory pressure the whole encode long.
IrisSlide::MemoryPressure always_critical() noexcept { return IrisSlide::MemoryPressure::CRITICAL; }
IrisSlide::MemoryPressure always_normal() noexcept { return IrisSlide::MemoryPressure::NORMAL; }

/// The smallest budget create_encoder accepts for a Z-stack of @p planes and @p size at
/// @p concurrency, read from its refusal of a 1-byte budget, so no test copies the encoder's arithmetic.
std::uint64_t smallest_budget(const ScratchFolder& folder, std::uint32_t planes, IrisSlide::LayerSize size, std::uint32_t concurrency,
                              std::uint32_t layer_step = 2)
{
    IrisSlide::EncoderProgress progress;
    const auto refused = encode_stack(folder, planes, IrisSlide::TILE_ENCODING_AV1, progress, IrisSlide::EFFORT_DEFAULT, size, 1, concurrency,
                                      IrisSlide::memory_pressure, layer_step);
    constexpr std::string_view BELOW = "below the ";
    const auto from = refused.message.find(BELOW);
    REQUIRE(from != std::string::npos);
    return std::stoull(refused.message.substr(from + BELOW.size()));
}
} // namespace

TEST_CASE("Every tile of an AV1 slide the encoder writes is one plane dav1d decodes, BT.601 full range", "[Encode_13]")
{
    const ScratchFolder folder;
    IrisSlide::EncoderProgress progress;
    const auto created = encode_stack(folder, 1, IrisSlide::TILE_ENCODING_AV1, progress);
    INFO(created.message << progress.error);
    REQUIRE(progress.state == IrisSlide::EncoderState::DONE);
    Iris::File::Parser parser;
    REQUIRE(Iris::File::create_parser({.filepath = progress.file}, parser).succeeded());
    const Iris::File::Abstraction::File* file = nullptr;
    REQUIRE(parser.abstraction(file).succeeded());
    CHECK(file->tileTable.encoding == IrisSlide::TILE_ENCODING_AV1);
    std::size_t tiles = 0;
    for (std::uint32_t layer = 0; layer < file->tileTable.layers.size(); ++layer)
        for (std::uint32_t tile = 0; tile < file->tileTable.layers[layer].size(); ++tile) {
            INFO("layer " << layer << ", tile " << tile);
            std::span<const std::uint8_t> stream;
            REQUIRE(parser.tile(layer, tile, stream).succeeded());
            const auto decoded = decode(stream);
            REQUIRE(decoded.size() == 1);
            CHECK(decoded.front().frame_type == DAV1D_FRAME_TYPE_KEY);
            CHECK(decoded.front().sequence.mtrx == DAV1D_MC_BT601);
            CHECK(decoded.front().sequence.color_range == FULL_RANGE);
            ++tiles;
        }
    CHECK(tiles == 3 * 3 + 2 * 2 + 1);
}

// RTM Encode_13
TEST_CASE("A Z-stacked slide is written with every focal plane of every tile, in Z order from the first", "[Encode_13]")
{
    // ZStackSource_27.9, Q24 (resolved 2026-11-27): five planes, written in Z order, the first plane
    // the key frame and each later plane an inter frame.
    constexpr std::uint32_t STACK_PLANES = 5;
    const ScratchFolder folder;
    IrisSlide::EncoderProgress progress;
    const auto created = encode_stack(folder, STACK_PLANES, IrisSlide::TILE_ENCODING_AV1, progress);
    INFO(created.message << progress.error);
    REQUIRE(progress.state == IrisSlide::EncoderState::DONE);
    Iris::File::Parser parser;
    REQUIRE(Iris::File::create_parser({.filepath = progress.file}, parser).succeeded());
    const Iris::File::Abstraction::File* file = nullptr;
    REQUIRE(parser.abstraction(file).succeeded());
    CHECK(std::abs(file->micronsPerPlane - 1.f) < 1e-6f);
    REQUIRE(file->tileTable.planes.size() == file->tileTable.layers.size());
    for (const auto planes : file->tileTable.planes) CHECK(planes == STACK_PLANES);
    for (std::uint32_t layer = 0; layer < file->tileTable.layers.size(); ++layer)
        for (std::uint32_t tile = 0; tile < file->tileTable.layers[layer].size(); ++tile) {
            INFO("layer " << layer << ", tile " << tile);
            std::uint16_t planes = 0;
            REQUIRE(parser.tile_planes(layer, tile, planes).succeeded());
            CHECK(planes == STACK_PLANES);
            std::span<const std::uint8_t> stream;
            REQUIRE(parser.tile(layer, tile, stream).succeeded());
            const auto decoded = decode(stream);
            REQUIRE(decoded.size() == STACK_PLANES);
            CHECK(decoded.front().frame_type == DAV1D_FRAME_TYPE_KEY);
            for (std::size_t p = 1; p < STACK_PLANES; ++p) CHECK(decoded[p].frame_type == DAV1D_FRAME_TYPE_INTER);
        }
    // At full resolution, tile (0, 0) is the source's own tile: each decoded plane matches the
    // plane of its position: frame k is plane k.
    StackSource source(SLIDE, STACK_PLANES);
    std::vector<std::uint8_t> planes(STACK_PLANES * SIDE * SIDE * RGBA);
    source.read_tile(0, 0, planes);
    const auto full = static_cast<std::uint32_t>(file->tileTable.layers.size() - 1);
    std::span<const std::uint8_t> stream;
    REQUIRE(parser.tile(full, 0, stream).succeeded());
    const auto decoded = decode(stream);
    REQUIRE(decoded.size() == STACK_PLANES);
    for (std::size_t k = 0; k < STACK_PLANES; ++k) {
        INFO("frame and plane " << k);
        const auto plane = std::span<const std::uint8_t>(planes).subspan(k * SIDE * SIDE * RGBA, SIDE * SIDE * RGBA);
        const auto source_luma = IrisSlide::tile_to_i420(plane, Iris::FORMAT_R8G8B8A8);
        CHECK(luma_psnr(decoded[k].luma, std::span(source_luma).first(SIDE * SIDE)) > LUMA_PSNR_FLOOR_DB);
    }
}

TEST_CASE("A Z-stacked encode at the smallest budget it accepts stays within it", "[Encode_11][Encode_13]")
{
    // ZStackBudget_27.10: a five-plane encode of the maintainer's emulated Z-stack peaked at 6289 MiB
    // of a 6.0 GiB budget.
    constexpr std::uint32_t STACK_PLANES = 5, WORKERS = 4;
    constexpr IrisSlide::LayerSize WIDE {.width = 2000, .height = 2000};   // 8 x 8 tiles
    const ScratchFolder folder;
    IrisSlide::EncoderProgress progress;
    const std::uint64_t smallest = smallest_budget(folder, STACK_PLANES, WIDE, WORKERS);
    const auto created = encode_stack(folder, STACK_PLANES, IrisSlide::TILE_ENCODING_AV1, progress, IrisSlide::EFFORT_DEFAULT, WIDE, smallest, WORKERS);
    INFO(created.message << progress.error);
    REQUIRE(progress.state == IrisSlide::EncoderState::DONE);
    INFO("peak " << progress.peak_resident_bytes << " of " << smallest);
    CHECK(progress.peak_resident_bytes <= smallest);
}

TEST_CASE("Under critical memory pressure an encode keeps to the least the slide needs, whatever its budget", "[Encode_11]")
{
    // RTM Encode_11 (D26): the budget is the ceiling, and under pressure new rows are admitted
    // against the slide's smallest budget.
    constexpr std::uint32_t STACK_PLANES = 5, WORKERS = 4;
    constexpr IrisSlide::LayerSize WIDE {.width = 2000, .height = 2000};   // 8 x 8 tiles
    constexpr std::uint64_t ROOMY = 1ull << 30;
    const ScratchFolder folder;
    IrisSlide::EncoderProgress progress;
    const std::uint64_t smallest = smallest_budget(folder, STACK_PLANES, WIDE, WORKERS);
    REQUIRE(smallest < ROOMY);
    const auto created = encode_stack(folder, STACK_PLANES, IrisSlide::TILE_ENCODING_AV1, progress, IrisSlide::EFFORT_DEFAULT, WIDE,
                                      ROOMY, WORKERS, always_critical);
    INFO(created.message << progress.error);
    REQUIRE(progress.state == IrisSlide::EncoderState::DONE);
    INFO("peak " << progress.peak_resident_bytes << " of the smallest budget " << smallest);
    CHECK(progress.peak_resident_bytes <= smallest);
}

TEST_CASE("With no memory pressure an encode still keeps to the least the slide needs, whatever its budget", "[Encode_11]")
{
    // RTM Encode_11 (FreedOnReduce_45.29): a row's pixels are freed by the completion of the last row above that
    // reduces from them, and base rows are admitted only as the working set needs them, so a roomy budget is a ceiling
    // the encode never nears. A slide 8 tiles wide and 32 tall, one plane, at a layer step of 2 and of 4 (two 2x
    // reductions through a layer that is reduced from and never written): before this, every base row was admitted at
    // once against the budget, and each kept its pixels until the row above it was written.
    constexpr std::uint32_t WORKERS = 4;
    constexpr IrisSlide::LayerSize TALL {.width = 2000, .height = 8000};   // 8 x 32 tiles
    constexpr std::uint64_t ROOMY = 1ull << 30;
    for (const std::uint32_t layer_step : {2U, 4U}) {
        INFO("layer step " << layer_step);
        const ScratchFolder folder;
        IrisSlide::EncoderProgress progress;
        const std::uint64_t smallest = smallest_budget(folder, 1, TALL, WORKERS, layer_step);
        REQUIRE(smallest < ROOMY);
        const auto created = encode_stack(folder, 1, IrisSlide::TILE_ENCODING_AV1, progress, IrisSlide::EFFORT_DEFAULT, TALL, ROOMY, WORKERS,
                                          always_normal, layer_step);
        INFO(created.message << progress.error);
        REQUIRE(progress.state == IrisSlide::EncoderState::DONE);
        INFO("peak " << progress.peak_resident_bytes << " of the smallest budget " << smallest);
        CHECK(progress.peak_resident_bytes <= smallest);
    }
}

TEST_CASE("A JPEG encode of a Z-stacked source is refused naming its planes", "[Encode_09][Encode_13]")
{
    const ScratchFolder folder;
    IrisSlide::EncoderProgress progress;
    const auto created = encode_stack(folder, 5, IrisSlide::TILE_ENCODING_JPEG, progress);
    CHECK_THAT(created.message, ContainsSubstring("5 focal planes") && ContainsSubstring("JPEG"));
}

TEST_CASE("One focal plane is a bare AV1 stream dav1d decodes: BT.601 full range, 8-bit 4:2:0, the full still-picture header", "[Encode_13]")
{
    const auto tile = in_focus_tile();
    const std::vector<std::span<const std::uint8_t>> planes {tile};
    const auto stream = IrisSlide::encode_av1_tile(planes, QUALITY);
    REQUIRE(stream.size() > 2);
    CHECK(stream[0] == IrisSlide::TEMPORAL_DELIMITER[0]);
    CHECK(stream[1] == IrisSlide::TEMPORAL_DELIMITER[1]);
    const auto obus = obus_of(stream);
    CHECK(obus.front().type == ObuType::TEMPORAL_DELIMITER);
    const auto decoded = decode(stream);
    REQUIRE(decoded.size() == 1);
    const auto& sequence = decoded.front().sequence;
    CHECK(sequence.profile == int(IrisSlide::AV1_PROFILE_MAIN));
    CHECK(sequence.hbd == EIGHT_BIT);
    CHECK(decoded.front().layout == DAV1D_PIXEL_LAYOUT_I420);
    CHECK(sequence.mtrx == DAV1D_MC_BT601);
    CHECK(sequence.color_range == FULL_RANGE);
    CHECK(sequence.still_picture == 1);
    CHECK(sequence.reduced_still_picture_header == 0);
    CHECK(decoded.front().frame_type == DAV1D_FRAME_TYPE_KEY);
    const auto source = IrisSlide::tile_to_i420(tile, Iris::FORMAT_R8G8B8A8);
    CHECK(luma_psnr(decoded.front().luma, std::span(source).first(SIDE * SIDE)) > LUMA_PSNR_FLOOR_DB);
}

#if IRIS_SLIDE_VIDEO_EXT
namespace {
/// The vulkan tier's stream of @p tile, encoded at q-index @p qindex, from the arena where @p in_arena, else from its pixels.
std::vector<std::uint8_t> video_stream (IrisSlide::VideoExt::Av1Tiles& tiles, const std::vector<std::uint8_t>& tile, std::uint32_t qindex,
                                        bool in_arena)
{
    std::promise<std::pair<Iris::Buffer, Iris::Result>> done;
    auto encoded = done.get_future();
    auto on_encoded = [&done](Iris::Buffer stream, Iris::Buffer, Iris::Result result) { done.set_value({std::move(stream), std::move(result)}); };
    if (in_arena) {   // the arena's layout, R, G, B, as a base tile's slot holds it
        const std::span<std::uint8_t> arena = tiles.arena();
        for (std::size_t p = 0; p < SIDE * SIDE; ++p) std::memcpy(&arena[p * 3], &tile[p * RGBA], 3);
        tiles.encode_arena(0, Iris::FORMAT_R8G8B8, qindex, IrisSlide::VideoExt::TileResidence::HOST, std::move(on_encoded));
    } else {
        tiles.encode_pixels(tile, Iris::FORMAT_R8G8B8A8, qindex, std::move(on_encoded));
    }
    auto [stream, result] = encoded.get();
    INFO(result.message);
    REQUIRE(result.succeeded());
    REQUIRE(stream);
    const auto* bytes = static_cast<const std::uint8_t*>(stream->data());
    return {bytes, bytes + stream->size()};
}
} // namespace

// RTM Encode_40 (VideoExtAv1Tiles_48.10): run by hand where a driver offers VK_KHR_video_encode_av1 (GpuEncodeTestsPlaced_48.12).
TEST_CASE("Vulkan video encodes a tile in D22's one-plane form at av1_qindex and the same bytes each run", "[.][Encode_40]")
{
    // The tier takes the q-index the quality names, as libaom does, and its quality is what the device's encoder gives at
    // that step (decided 2026-12-17 by the maintainer): on the RTX 5070 at quality 90, 51.44 dB against libaom's 52.49 dB
    // on this tile (driver 610.88, 2026-12-17). The case requires the q-index and the floor libaom's own case requires,
    // and reports the gap.
    const auto tile = in_focus_tile();
    IrisSlide::VideoExt::Av1Tiles tiles(SIDE * SIDE * IrisSlide::RGB_BYTES);
    const std::uint32_t qindex = IrisSlide::av1_qindex(QUALITY);
    const auto stream = video_stream(tiles, tile, qindex, false);
    CHECK(video_stream(tiles, tile, qindex, false) == stream);   // D24, per tier: the same bytes each run
    CHECK(video_stream(tiles, tile, qindex, true) == stream);    // read in place in the arena, the same pixels and bytes
    REQUIRE(stream.size() > 2);
    CHECK(stream[0] == IrisSlide::TEMPORAL_DELIMITER[0]);
    CHECK(stream[1] == IrisSlide::TEMPORAL_DELIMITER[1]);
    const auto decoded = decode(stream);
    REQUIRE(decoded.size() == 1);
    const auto& sequence = decoded.front().sequence;
    CHECK(sequence.profile == int(IrisSlide::AV1_PROFILE_MAIN));
    CHECK(sequence.hbd == EIGHT_BIT);
    CHECK(decoded.front().layout == DAV1D_PIXEL_LAYOUT_I420);
    CHECK(sequence.mtrx == DAV1D_MC_BT601);
    CHECK(sequence.color_range == FULL_RANGE);
    CHECK(sequence.still_picture == 1);
    CHECK(sequence.reduced_still_picture_header == 0);
    CHECK(decoded.front().frame_type == DAV1D_FRAME_TYPE_KEY);
    CHECK(std::uint32_t(decoded.front().q_index) == qindex);
    const auto source = IrisSlide::tile_to_i420(tile, Iris::FORMAT_R8G8B8A8);
    const std::vector<std::span<const std::uint8_t>> one {tile};
    const auto libaom = decode(IrisSlide::encode_av1_tile(one, QUALITY));
    REQUIRE(libaom.size() == 1);
    const double video_db = luma_psnr(decoded.front().luma, std::span(source).first(SIDE * SIDE));
    const double libaom_db = luma_psnr(libaom.front().luma, std::span(source).first(SIDE * SIDE));
    INFO("luma PSNR: Vulkan video " << video_db << " dB, libaom " << libaom_db << " dB; " << stream.size() << " bytes");
    CHECK(video_db > LUMA_PSNR_FLOOR_DB);
}

// RTM Encode_45 (D49 amended 2026-12-18): the vulkan tier hands back each tile's reconstruction, the picture its encode
// reconstructed, which is dav1d's decode of its stream, so the encoder scores and corrects the tile without decoding it again.
TEST_CASE("The vulkan tier's reconstruction of a tile is dav1d's decode of its stream", "[.][Encode_45]")
{
    const auto tile = in_focus_tile();
    IrisSlide::VideoExt::Av1Tiles tiles(SIDE * SIDE * IrisSlide::RGB_BYTES);
    std::promise<std::tuple<Iris::Buffer, Iris::Buffer, Iris::Result>> done;
    auto encoded = done.get_future();
    tiles.encode_pixels(tile, Iris::FORMAT_R8G8B8A8, IrisSlide::av1_qindex(QUALITY),
                        [&done](Iris::Buffer stream, Iris::Buffer reconstruction, Iris::Result result) {
        done.set_value({std::move(stream), std::move(reconstruction), std::move(result)});
    });
    auto [stream, reconstruction, result] = encoded.get();
    INFO(result.message);
    REQUIRE(result.succeeded());
    REQUIRE(stream);
    REQUIRE(reconstruction);
    // NV12: the luma plane, then blue and red difference interleaved, a quarter of the pixels each.
    REQUIRE(reconstruction->size() == SIDE * SIDE * 3 / 2);
    const auto* bytes = static_cast<const std::uint8_t*>(stream->data());
    const auto decoded = decode(std::vector<std::uint8_t>(bytes, bytes + stream->size()));
    REQUIRE(decoded.size() == 1);
    const auto* nv12 = static_cast<const std::uint8_t*>(reconstruction->data());
    std::size_t differing = 0;
    for (std::size_t p = 0; p < SIDE * SIDE; ++p) differing += nv12[p] != decoded.front().luma[p];
    const std::uint8_t* chroma = nv12 + SIDE * SIDE;
    for (std::size_t c = 0; c < decoded.front().cb.size(); ++c)
        differing += (chroma[2 * c] != decoded.front().cb[c]) + (chroma[2 * c + 1] != decoded.front().cr[c]);
    INFO(differing << " of " << reconstruction->size() << " samples differ from dav1d's decode");
    CHECK(differing == 0);
}
#endif

TEST_CASE("An emulated Z-stack is one AV1 stream: the first plane the key frame, then an inter frame per plane", "[Encode_13]")
{
    const auto planes = z_stack();
    const auto stream = IrisSlide::encode_av1_tile(spans_of(planes), QUALITY);
    const auto obus = obus_of(stream);
    std::size_t delimiters = 0, sequence_headers = 0;
    for (const auto& obu : obus) {
        delimiters += obu.type == ObuType::TEMPORAL_DELIMITER;
        sequence_headers += obu.type == ObuType::SEQUENCE_HEADER;
    }
    CHECK(delimiters == planes.size());   // one temporal unit per plane
    CHECK(sequence_headers == 1);         // the sequence header in the first unit alone
    CHECK(obus[0].type == ObuType::TEMPORAL_DELIMITER);
    CHECK(obus[1].type == ObuType::SEQUENCE_HEADER);
    const auto decoded = decode(stream);
    REQUIRE(decoded.size() == planes.size());
    CHECK(decoded.front().sequence.still_picture == 0);
    CHECK(decoded.front().frame_type == DAV1D_FRAME_TYPE_KEY);
    for (std::size_t plane = 0; plane < planes.size(); ++plane) {
        INFO("plane " << plane);
        if (plane > 0) CHECK(decoded[plane].frame_type == DAV1D_FRAME_TYPE_INTER);
        CHECK(decoded[plane].sequence.mtrx == DAV1D_MC_BT601);
        CHECK(decoded[plane].sequence.color_range == FULL_RANGE);
        const auto source = IrisSlide::tile_to_i420(planes[plane], Iris::FORMAT_R8G8B8A8);
        CHECK(luma_psnr(decoded[plane].luma, std::span(source).first(SIDE * SIDE)) > LUMA_PSNR_FLOOR_DB);
    }
}

TEST_CASE("Every plane of a stack is coded at the quantizer its quality names, the key frame included", "[Encode_13]")
{
    // A key frame that later planes reference is given a finer quantizer by libaom's rate control
    // unless the range is pinned (found 2026-11-27: a five-plane tissue tile at quality 90 had its key
    // frame at q-index 2 and the rest at 24, 2.63 times the in-focus plane alone; on this test's
    // synthetic stack the key frame was at q-index 1).
    const auto planes = z_stack();
    const std::vector<std::span<const std::uint8_t>> one {planes.front()};
    const auto alone = decode(IrisSlide::encode_av1_tile(one, QUALITY));
    const auto stack = decode(IrisSlide::encode_av1_tile(spans_of(planes), QUALITY));
    REQUIRE(alone.size() == 1);
    REQUIRE(stack.size() == planes.size());
    for (std::size_t plane = 0; plane < stack.size(); ++plane) {
        INFO("stream position " << plane);
        CHECK(stack[plane].q_index == alone.front().q_index);
    }
}

TEST_CASE("libaom codes a plane at the q-index av1_qindex gives its quality", "[Encode_13]")
{
    // TileEncoderSeam_48.3: one mapping from quality to the quantizer libaom takes and the q-index a device's encoder
    // takes, so the two tiers quantize at the same step.
    const auto planes = z_stack();
    const std::vector<std::span<const std::uint8_t>> one {planes.front()};
    for (const std::uint32_t quality : {std::uint32_t{IrisSlide::QUALITY_MIN}, 50U, 80U, std::uint32_t{IrisSlide::QUALITY_MAX}}) {
        INFO("quality " << quality);
        const auto frames = decode(IrisSlide::encode_av1_tile(one, quality));
        REQUIRE(frames.size() == 1);
        CHECK(std::uint32_t(frames.front().q_index) == IrisSlide::av1_qindex(quality));
    }
}

TEST_CASE("Every effort encodes a plane at the quantizer its quality names, and an effort above EFFORT_MAX is refused naming it", "[Encode_16]")
{
    // RTM Encode_16: effort maps to libaom's speed, 6 - effort (D25); one plane keeps the slowest
    // speed's cost small.
    const auto tile = in_focus_tile();
    const std::vector<std::span<const std::uint8_t>> one {tile};
    const auto fastest = decode(IrisSlide::encode_av1_tile(one, QUALITY, IrisSlide::EFFORT_MIN));
    const auto slowest = decode(IrisSlide::encode_av1_tile(one, QUALITY, IrisSlide::EFFORT_MAX));
    REQUIRE(fastest.size() == 1);
    REQUIRE(slowest.size() == 1);
    CHECK(slowest.front().q_index == fastest.front().q_index);
    const auto source = IrisSlide::tile_to_i420(tile, Iris::FORMAT_R8G8B8A8);
    CHECK(luma_psnr(slowest.front().luma, std::span(source).first(SIDE * SIDE)) > LUMA_PSNR_FLOOR_DB);
    CHECK_THROWS_WITH(IrisSlide::encode_av1_tile(one, QUALITY, static_cast<IrisSlide::Effort>(IrisSlide::EFFORT_MAX + 1)),
                      ContainsSubstring("effort 7"));
}

TEST_CASE("A one-plane tile encodes at libaom's all-intra usage and a Z-stack at good quality, each speed counting down from effort 0", "[Encode_16]")
{
    // RTM Encode_16 (Av1AllIntra_47.3): one plane predicts from nothing but itself, so it takes the all-intra
    // usage, every frame a key frame, at AV1_ALL_INTRA_FASTEST_CPU_USED - effort; a stack keeps good quality.
    for (int effort = IrisSlide::EFFORT_MIN; effort <= IrisSlide::EFFORT_MAX; ++effort) {
        INFO("effort " << effort);
        const auto one = IrisSlide::av1_settings(1, static_cast<IrisSlide::Effort>(effort));
        CHECK(one.usage == IrisSlide::Av1Usage::ALL_INTRA);
        CHECK(one.cpu_used == IrisSlide::AV1_ALL_INTRA_FASTEST_CPU_USED - effort);
        CHECK(one.key_frame_distance == 0);
        const auto stack = IrisSlide::av1_settings(5, static_cast<IrisSlide::Effort>(effort));
        CHECK(stack.usage == IrisSlide::Av1Usage::GOOD_QUALITY);
        CHECK(stack.cpu_used == IrisSlide::AV1_FASTEST_CPU_USED - effort);
        CHECK(stack.key_frame_distance == 5);
    }
}

TEST_CASE("An AV1 slide encodes at an effort above the default, every tile decoding", "[Encode_16]")
{
    // RTM Encode_16: the caller's effort reaches each tile's encode through the encoder (D25).
    const ScratchFolder folder;
    IrisSlide::EncoderProgress progress;
    const auto created = encode_stack(folder, 1, IrisSlide::TILE_ENCODING_AV1, progress, static_cast<IrisSlide::Effort>(IrisSlide::EFFORT_MIN + 1));
    INFO(created.message << progress.error);
    REQUIRE(progress.state == IrisSlide::EncoderState::DONE);
    Iris::File::Parser parser;
    REQUIRE(Iris::File::create_parser({.filepath = progress.file}, parser).succeeded());
    const Iris::File::Abstraction::File* file = nullptr;
    REQUIRE(parser.abstraction(file).succeeded());
    for (std::uint32_t layer = 0; layer < file->tileTable.layers.size(); ++layer)
        for (std::uint32_t tile = 0; tile < file->tileTable.layers[layer].size(); ++tile) {
            std::span<const std::uint8_t> stream;
            REQUIRE(parser.tile(layer, tile, stream).succeeded());
            CHECK(decode(stream).size() == 1);
        }
}

TEST_CASE("AV1 takes 4:2:0 when no subsampling is named, and a source of 0 or over 65535 planes is refused naming it", "[Encode_09][Encode_13]")
{
    CHECK(IrisSlide::default_subsampling(IrisSlide::TILE_ENCODING_AV1) == IrisSlide::SUBSAMPLE_420);
    CHECK(IrisSlide::default_subsampling(IrisSlide::TILE_ENCODING_JPEG) == IrisSlide::SUBSAMPLE_DEFAULT);
    const ScratchFolder folder;
    IrisSlide::EncoderProgress progress;
    CHECK_THAT(encode_stack(folder, 0, IrisSlide::TILE_ENCODING_AV1, progress).message, ContainsSubstring("0 focal planes"));
    CHECK_THAT(encode_stack(folder, 65536, IrisSlide::TILE_ENCODING_AV1, progress).message, ContainsSubstring("65536 focal planes"));
}

TEST_CASE("The same planes and quality give the same AV1 bytes", "[Encode_12][Encode_13]")
{
    const auto planes = z_stack();
    CHECK(IrisSlide::encode_av1_tile(spans_of(planes), QUALITY) == IrisSlide::encode_av1_tile(spans_of(planes), QUALITY));
}

TEST_CASE("A tile's 4:2:0 is BT.601's at full range, rounded to the nearest level: no plane is low or high on average", "[Encode_13]")
{
    // Gradients under noise that reach neither end of a channel, so no level is clamped and each mean is the rounding's own.
    std::mt19937 random(20261226);
    std::uniform_int_distribution<int> noise(-24, 24);
    std::vector<std::uint8_t> tile(SIDE * SIDE * RGBA);
    for (std::size_t p = 0; p < SIDE * SIDE; ++p) {
        const int x = int(p % SIDE), y = int(p / SIDE);
        tile[p * RGBA] = std::uint8_t(28 + x * 3 / 4 + noise(random));
        tile[p * RGBA + 1] = std::uint8_t(28 + y * 3 / 4 + noise(random));
        tile[p * RGBA + 2] = std::uint8_t(28 + (x + y) * 3 / 8 + noise(random));
        tile[p * RGBA + 3] = 0xFF;
    }
    // BT.601's luma weights, and the spans of its color differences (Rec. ITU-R BT.601-7, 2.5.1 and 2.5.2).
    constexpr double RED = 0.299, GREEN = 0.587, BLUE = 0.114, ZERO_CHROMA = 128.0, BLUE_SPAN = 1.772, RED_SPAN = 1.402;
    const auto i420 = IrisSlide::tile_to_i420(tile, Iris::FORMAT_R8G8B8A8);
    const std::size_t half = SIDE / 2, u_plane = SIDE * SIDE, v_plane = u_plane + half * half;
    double luma_error = 0, u_error = 0, v_error = 0;
    for (std::size_t block = 0; block < half * half; ++block) {
        const std::size_t first = (block / half * SIDE + block % half) * 2;
        double r = 0, g = 0, b = 0;
        for (const std::size_t p : {first, first + 1, first + SIDE, first + SIDE + 1}) {
            const auto* px = &tile[p * RGBA];
            r += px[0] / 4.0;
            g += px[1] / 4.0;
            b += px[2] / 4.0;
            luma_error += i420[p] - (RED * px[0] + GREEN * px[1] + BLUE * px[2]);
        }
        const double luma = RED * r + GREEN * g + BLUE * b;
        u_error += i420[u_plane + block] - (ZERO_CHROMA + (b - luma) / BLUE_SPAN);
        v_error += i420[v_plane + block] - (ZERO_CHROMA + (r - luma) / RED_SPAN);
    }
    constexpr double MEAN_ERROR_MOST = 0.1;   // in levels; rounded down, a plane is half a level low
    const double blocks = double(half * half);
    INFO("mean error in levels: Y " << luma_error / double(SIDE * SIDE) << ", U " << u_error / blocks << ", V " << v_error / blocks);
    CHECK(std::abs(luma_error / double(SIDE * SIDE)) < MEAN_ERROR_MOST);
    CHECK(std::abs(u_error / blocks) < MEAN_ERROR_MOST);
    CHECK(std::abs(v_error / blocks) < MEAN_ERROR_MOST);
}

TEST_CASE("A tile of one pure color is 4:2:0 at that color's levels, and 256 is held to 255", "[Encode_13]")
{
    struct Color { std::array<std::uint8_t, 3> rgb; std::uint8_t y, u, v; };
    // Y, U and V by BT.601 at full range in 8-bit weights: within a level of the exact ones. Red's V and blue's U are 256
    // before they are held to a byte.
    for (const Color& color : {Color {{0, 0, 0}, 0, 128, 128}, Color {{255, 255, 255}, 255, 128, 128}, Color {{255, 0, 0}, 77, 85, 255},
                               Color {{0, 0, 255}, 29, 255, 107}, Color {{0, 255, 0}, 149, 43, 21}}) {
        std::vector<std::uint8_t> tile(SIDE * SIDE * IrisSlide::RGB_BYTES);
        for (std::size_t i = 0; i < tile.size(); ++i) tile[i] = color.rgb[i % IrisSlide::RGB_BYTES];
        const auto i420 = IrisSlide::tile_to_i420(tile, Iris::FORMAT_R8G8B8);
        INFO("RGB " << int(color.rgb[0]) << ", " << int(color.rgb[1]) << ", " << int(color.rgb[2]));
        CHECK(int(i420.front()) == int(color.y));
        CHECK(int(i420[SIDE * SIDE]) == int(color.u));
        CHECK(int(i420.back()) == int(color.v));
    }
}

TEST_CASE("An AV1 tile with no planes, a wrong-sized plane, a blue-first layout or a quality outside 1-100 is refused naming it", "[Encode_13]")
{
    const auto tile = in_focus_tile();
    const std::vector<std::span<const std::uint8_t>> one {tile};
    CHECK_THROWS_WITH(IrisSlide::encode_av1_tile({}, QUALITY), ContainsSubstring("at least one focal plane"));
    const std::vector<std::uint8_t> short_tile(100);
    const std::vector<std::span<const std::uint8_t>> wrong {short_tile};
    CHECK_THROWS_WITH(IrisSlide::encode_av1_tile(wrong, QUALITY), ContainsSubstring("this one has 100"));
    for (const Iris::Format blue_first : {Iris::FORMAT_B8G8R8, Iris::FORMAT_B8G8R8A8})
        CHECK_THROWS_WITH(IrisSlide::tile_to_i420(tile, blue_first), ContainsSubstring("is not FORMAT_R8G8B8A8 or FORMAT_R8G8B8"));
    CHECK_THROWS_WITH(IrisSlide::encode_av1_tile(one, 0), ContainsSubstring("quality 0"));
    CHECK_THROWS_WITH(IrisSlide::encode_av1_tile(one, 101), ContainsSubstring("quality 101"));
}
