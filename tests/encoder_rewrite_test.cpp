// Copyright (c) 2026 Aptix Bio
//
// RTM Encode_09, Encode_10, Encode_11, Encode_12, Concurrency_04, Identity_07, Decode_13
// EncoderRewrite_24 (ARCHITECTURE D14): the rebuilt encoder reads a Source, derives every lower
// layer by the 2x reduction until the slide fits one tile, compresses each tile, and writes them
// through IFE's Builder in a fixed order, so the same source and options give the same bytes; every
// resident buffer is charged to one byte budget; every call returns a Result.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "IrisSlidePriv.hpp"
#include "IrisSlideEncoder.hpp"
#include "IrisSlideEncoderOptions.hpp"
#include "IrisSlideReduce.hpp"
#include "encoder_log.hpp"
#include "encoder_test_support.hpp"
#include "IrisSlideClinical.hpp"
#include "IrisSlideEncoderCipher.hpp"
#include "IFE_Parser.hpp"
#include "IFE_Primitives.hpp"
#include "IrisMemory.hpp"

/// EncoderTakesNetwork_32.5: an encode trains the slide's model by default; the cases here are not
/// about it.
static const IrisSlide::EncoderCipher NO_CIPHER {.model = IrisSlide::EncoderModel::MODEL_NONE};

using Catch::Matchers::ContainsSubstring;
using encoder_test::ScratchFolder;
using encoder_test::wait_for;

namespace {
constexpr std::size_t RGBA = IrisSlide::RGBA_BYTES;
constexpr std::uint8_t WHITE = 0xFF;
constexpr double JPEG_PSNR_FLOOR_DB = 35.0;   // quality 90, 4:2:2 on a smooth pattern
constexpr std::uint32_t LATE_WORKERS = 4;     // at least this many workers, so others make tiles while the first is held

/// A smooth synthetic slide with fine texture, white beyond its extent.
class PatternSource final : public IrisSlide::Source {
public:
    explicit PatternSource(IrisSlide::LayerSize size) : _size(size) {}
    IrisSlide::LayerSize size() const noexcept override { return _size; }
    const IrisSlide::SourceMeasurements& measurements() const noexcept override { return _measurements; }
    std::uint32_t planes() const noexcept override { return 1; }
    std::uint64_t read_scratch_bytes() const noexcept override { return 0; }
    void read_tile(std::uint32_t x, std::uint32_t y, std::span<std::uint8_t> rgba) override
    {
        for (std::uint32_t row = 0; row < IrisSlide::RECUT_TILE; ++row)
            for (std::uint32_t column = 0; column < IrisSlide::RECUT_TILE; ++column) {
                const std::uint64_t gx = std::uint64_t{x} * 256 + column, gy = std::uint64_t{y} * 256 + row;
                auto* px = &rgba[(std::size_t{row} * 256 + column) * RGBA];
                const bool inside = gx < _size.width && gy < _size.height;
                px[0] = inside ? static_cast<std::uint8_t>(64 + (gx / 16 + gy / 32) % 128) : WHITE;
                px[1] = inside ? static_cast<std::uint8_t>(32 + (gy * 3 / 64) % 160) : WHITE;
                px[2] = inside ? static_cast<std::uint8_t>(96 + (gx * 5 / 128) % 96) : WHITE;
                px[3] = WHITE;
            }
    }
private:
    IrisSlide::LayerSize _size;
    IrisSlide::SourceMeasurements _measurements {.microns_per_pixel = 0.25, .magnification = 40.0};
};


/// A PatternSource whose tile (2, 3) cannot be read.
class FailingSource final : public IrisSlide::Source {
public:
    explicit FailingSource(IrisSlide::LayerSize size) : _pattern(size) {}
    IrisSlide::LayerSize size() const noexcept override { return _pattern.size(); }
    const IrisSlide::SourceMeasurements& measurements() const noexcept override { return _pattern.measurements(); }
    std::uint32_t planes() const noexcept override { return 1; }
    std::uint64_t read_scratch_bytes() const noexcept override { return 0; }
    void read_tile(std::uint32_t x, std::uint32_t y, std::span<std::uint8_t> rgba) override
    {
        if (x == 2 && y == 3) throw std::runtime_error("tile (2, 3) is unreadable");
        _pattern.read_tile(x, y, rgba);
    }
private:
    PatternSource _pattern;
};

/// A PatternSource that holds back its first tile, (0, 0), until LATE_TILE_AFTER other tiles are read (or LATE_TILE_WAIT
/// has passed), so an encode on several workers makes that tile after others.
class LateFirstTileSource final : public IrisSlide::Source {
public:
    static constexpr std::uint32_t LATE_TILE_AFTER = 16;
    static constexpr std::chrono::seconds LATE_TILE_WAIT {10};
    explicit LateFirstTileSource(IrisSlide::LayerSize size) : _pattern(size) {}
    IrisSlide::LayerSize size() const noexcept override { return _pattern.size(); }
    const IrisSlide::SourceMeasurements& measurements() const noexcept override { return _pattern.measurements(); }
    std::uint32_t planes() const noexcept override { return 1; }
    std::uint64_t read_scratch_bytes() const noexcept override { return 0; }
    void read_tile(std::uint32_t x, std::uint32_t y, std::span<std::uint8_t> rgba) override
    {
        const bool is_first = x == 0 && y == 0;
        if (is_first) {
            std::unique_lock lock(_mutex);
            _others_read.wait_for(lock, LATE_TILE_WAIT, [this] { return _read >= LATE_TILE_AFTER; });
        }
        _pattern.read_tile(x, y, rgba);
        if (!is_first) {
            {
                const std::lock_guard lock(_mutex);
                ++_read;
            }
            _others_read.notify_all();
        }
    }
private:
    PatternSource           _pattern;
    std::mutex              _mutex;
    std::condition_variable _others_read;
    std::uint32_t           _read = 0;
};

/// Where tile @p tile of @p layer lies in @p slide's file: its stream's address in the slide's mapping.
const std::uint8_t* stream_of(const IrisSlide::Slide& slide, std::uint32_t layer, std::uint32_t tile)
{
    IrisSlide::TileGetInfo got;
    REQUIRE(IrisSlide::get_tile({.slide = slide, .layer = layer, .tile = tile}, got).succeeded());
    REQUIRE(got.stream);
    return static_cast<const std::uint8_t*>(got.stream->data());
}

/// Which of @p layer's tiles 0 to @p tiles - 1 lies first in @p slide's file.
std::uint32_t first_stream(const IrisSlide::Slide& slide, std::uint32_t layer, std::uint32_t tiles)
{
    std::uint32_t first = 0;
    for (std::uint32_t tile = 1; tile < tiles; ++tile)
        if (stream_of(slide, layer, tile) < stream_of(slide, layer, first)) first = tile;
    return first;
}

/// The files @p folder holds, hidden ones included.
std::size_t files_in(const std::filesystem::path& folder)
{
    return static_cast<std::size_t>(std::distance(std::filesystem::directory_iterator(folder), std::filesystem::directory_iterator()));
}

/// Encodes @p source, a PatternSource of @p size where none is given, into @p folder and waits for it to end.
IrisSlide::EncoderProgress encode(IrisSlide::LayerSize size, const std::filesystem::path& folder,
                                std::uint64_t budget = 0, std::uint32_t concurrency = std::thread::hardware_concurrency(),
                                std::uint32_t layer_step = 2, IrisSlide::Encoding encoding = IrisSlide::TILE_ENCODING_JPEG,
                                IrisSlide::TileWriteOrder write_order = IrisSlide::TileWriteOrder::ROW_ORDER,
                                std::unique_ptr<IrisSlide::Source> source = nullptr)
{
    if (!source) source = std::make_unique<PatternSource>(size);
    IrisSlide::Encoder encoder;
    IrisSlide::EncoderDesc desc {.source = folder / "pattern.dcm", .destination = folder,
                                 .memory_budget = budget, .concurrency = concurrency, .layer_step = layer_step};
    desc.encoding = encoding;
    desc.write_order = write_order;
    if (encoding == IrisSlide::TILE_ENCODING_AV1) desc.subsampling = IrisSlide::SUBSAMPLE_420;   // AV1 is 4:2:0 alone (D22)
    const auto created = IrisSlide::create_encoder(desc, NO_CIPHER, std::move(source), encoder);
    INFO(created.message);
    REQUIRE(created.succeeded());
    const auto started = IrisSlide::dispatch_encoder(encoder);
    INFO(started.message);
    REQUIRE(started.succeeded());
    const IrisSlide::EncoderProgress progress = wait_for(encoder);
    INFO(progress.error);
    REQUIRE(progress.state == IrisSlide::EncoderState::DONE);
    return progress;
}

std::vector<char> bytes_of(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}
} // namespace

TEST_CASE("The output is named for its source and tile encoding", "[Encode_09][Decode_13]")
{
    std::string name;
    REQUIRE(IrisSlide::encoder_output_name("slides/synthetic.dcm", IrisSlide::TILE_ENCODING_JPEG, name).succeeded());
    CHECK(name == "synthetic.jpeg.iris");
    REQUIRE(IrisSlide::encoder_output_name("slides/synthetic.dcm", IrisSlide::TILE_ENCODING_AV1, name).succeeded());
    CHECK(name == "synthetic.av1.iris");
    for (const IrisSlide::Encoding unread : encoder_test::UNREAD_ENCODINGS)
        CHECK_THAT(IrisSlide::encoder_output_name("slides/synthetic.dcm", unread, name).message,
                   ContainsSubstring(encoder_test::unread_encoding_name(unread)));
}

// RTM Encode_30 (CommandDefaults_45.34): the tuning Iris-Headers' EncoderDesc leaves unset is the encoder's.
TEST_CASE("A descriptor naming no encoding, quality or subsampling encodes AV1 tiles at quality 80, 4:2:0", "[Encode_30]")
{
    const ScratchFolder folder;
    IrisSlide::Encoder encoder;
    const IrisSlide::EncoderDesc desc {.source = folder.path / "pattern.dcm", .destination = folder.path};
    const auto created = IrisSlide::create_encoder(desc, NO_CIPHER, std::make_unique<PatternSource>(IrisSlide::LayerSize{.width = 600, .height = 600}), encoder);
    INFO(created.message);   // a 4:2:2 default would be refused here: AV1 tiles are 4:2:0 alone
    REQUIRE(created.succeeded());
    REQUIRE(IrisSlide::dispatch_encoder(encoder).succeeded());
    const IrisSlide::EncoderProgress done = wait_for(encoder);
    INFO(done.error);
    REQUIRE(done.state == IrisSlide::EncoderState::DONE);
    CHECK(done.file.filename() == "pattern.av1.iris");
    const auto slide = IrisSlide::open_slide({.filePath = done.file.string()});
    REQUIRE(slide);
    IrisSlide::SlideInfo info;
    REQUIRE(IrisSlide::get_slide_info(slide, info).succeeded());
    CHECK(info.encoding == IrisSlide::TILE_ENCODING_AV1);
    std::filesystem::path log_path = done.file;
    log_path.replace_extension(".log");
    // The log read through a mapping, as every file is (encoder_log.hpp).
    CHECK(encoder_test::value_of(encoder_test::read_log(log_path), "quality") == "80");
}

TEST_CASE("Each subsampling name reads as its enumerator and back", "[Encode_09]")
{
    CHECK(IrisSlide::subsampling_of("444") == IrisSlide::SUBSAMPLE_444);
    CHECK(IrisSlide::subsampling_of("422") == IrisSlide::SUBSAMPLE_422);
    CHECK(IrisSlide::subsampling_of("420") == IrisSlide::SUBSAMPLE_420);
    for (const auto& row : IrisSlide::SUBSAMPLING_NAMES) CHECK(IrisSlide::subsampling_name(row.subsampling) == row.name);
    CHECK_THROWS_WITH(IrisSlide::subsampling_of("411"), ContainsSubstring("\"411\""));
}

TEST_CASE("create_encoder refuses what it cannot encode, naming the value", "[Encode_09][Decode_13]")
{
    const ScratchFolder folder;
    IrisSlide::Encoder encoder;
    const auto source = [] { return std::make_unique<PatternSource>(IrisSlide::LayerSize{.width = 600, .height = 600}); };
    IrisSlide::EncoderDesc desc {.source = folder.path / "s.dcm", .destination = folder.path};
    for (const IrisSlide::Encoding unread : encoder_test::UNREAD_ENCODINGS) {
        desc.encoding = unread;
        CHECK_THAT(IrisSlide::create_encoder(desc, source(), encoder).message,
                   ContainsSubstring(encoder_test::unread_encoding_name(unread)));
    }
    desc.encoding = IrisSlide::TILE_ENCODING_JPEG;
    desc.quality = IrisSlide::QUALITY_MAX + 1;   // QUALITY_ENCODER_DEFAULT, 0, asks for the encoder's own (RTM Encode_30)
    CHECK_THAT(IrisSlide::create_encoder(desc, source(), encoder).message, ContainsSubstring("quality 101"));
    desc.quality = IrisSlide::QUALITY_DEFAULT;
    desc.destination = folder.path / "missing";
    CHECK_THAT(IrisSlide::create_encoder(desc, source(), encoder).message, ContainsSubstring("missing"));
    desc.destination = folder.path;
    desc.memory_budget = 1024;
    CHECK_THAT(IrisSlide::create_encoder(desc, source(), encoder).message, ContainsSubstring("1024"));
    desc.source = folder.path / "absent.dcm";
    desc.memory_budget = 0;
    CHECK_THAT(IrisSlide::create_encoder(desc, NO_CIPHER, encoder).message, ContainsSubstring("absent.dcm"));
}

TEST_CASE("An encoder dispatched twice refuses the second dispatch by name", "[Encode_09]")
{
    const ScratchFolder folder;
    IrisSlide::Encoder encoder;
    const IrisSlide::EncoderDesc desc {.source = folder.path / "s.dcm", .destination = folder.path};
    REQUIRE(IrisSlide::create_encoder(desc, NO_CIPHER, std::make_unique<PatternSource>(IrisSlide::LayerSize{.width = 600, .height = 600}), encoder).succeeded());
    REQUIRE(IrisSlide::dispatch_encoder(encoder).succeeded());
    const auto again = IrisSlide::dispatch_encoder(encoder);
    CHECK(again.failed());
    CHECK_THAT(again.message, ContainsSubstring("dispatched"));
    const IrisSlide::EncoderProgress progress = wait_for(encoder);
    CHECK(progress.state == IrisSlide::EncoderState::DONE);
}

TEST_CASE("A 9-tile-wide slide gets 4 derived layers, the last one tile, its base close to the source",
          "[Encode_10][Concurrency_04]")
{
    const ScratchFolder folder;
    const IrisSlide::LayerSize size {.width = 2300, .height = 2100};
    const auto done = encode(size, folder.path);
    const auto slide = IrisSlide::open_slide({.filePath = done.file.string()});
    REQUIRE(slide);
    IrisSlide::SlideInfo info;
    REQUIRE(IrisSlide::get_slide_info(slide, info).succeeded());
    REQUIRE(info.extent.layers.size() == 5);
    const std::vector<std::pair<std::uint32_t, std::uint32_t>> tiles {{1, 1}, {2, 2}, {3, 3}, {5, 5}, {9, 9}};
    for (std::size_t l = 0; l < tiles.size(); ++l) {
        CHECK(info.extent.layers[l].xTiles == tiles[l].first);
        CHECK(info.extent.layers[l].yTiles == tiles[l].second);
    }
    CHECK(info.metadata.micronsPerPixel > 0.f);
    PatternSource source(size);
    std::vector<std::uint8_t> expected(IrisSlide::TILE_BYTES);
    source.read_tile(4, 4, expected);
    const auto decoded = IrisSlide::read_slide_tile({.slide = slide, .layerIndex = 4, .tileIndex = 4 * 9 + 4,
                                                     .desiredFormat = Iris::FORMAT_R8G8B8A8});
    REQUIRE(decoded);
    const auto* got = static_cast<const std::uint8_t*>(decoded->data());
    double squared = 0;
    for (std::size_t i = 0; i < expected.size(); ++i)
        if (i % RGBA != 3) squared += (double(expected[i]) - got[i]) * (double(expected[i]) - got[i]);
    const double psnr = 10.0 * std::log10(255.0 * 255.0 / (squared / (expected.size() * 3 / 4)));
    INFO("PSNR " << psnr << " dB");
    CHECK(psnr >= JPEG_PSNR_FLOOR_DB);
}

TEST_CASE("The slide's extent is the source's size at the highest-resolution layer, at layer steps 2 and 4", "[Encode_17]")
{
    // RTM Encode_17 (decided 2026-11-29): TILE_TABLE.X_EXTENT and Y_EXTENT are the slide's size in pixels
    // at its highest-resolution layer, as IFE defines them, so SlideInfo::extent is the source's own
    // 2300 x 2100 whatever the layer step; the layers keep their tiles and scales.
    const IrisSlide::LayerSize size {.width = 2300, .height = 2100};
    for (const std::uint32_t step : {2u, 4u}) {
        INFO("layer step " << step);
        const ScratchFolder folder;
        const auto done = encode(size, folder.path, 0, std::thread::hardware_concurrency(), step);
        const auto slide = IrisSlide::open_slide({.filePath = done.file.string()});
        REQUIRE(slide);
        IrisSlide::SlideInfo info;
        REQUIRE(IrisSlide::get_slide_info(slide, info).succeeded());
        CHECK(info.extent.width == size.width);
        CHECK(info.extent.height == size.height);
        CHECK(info.extent.layers.back().xTiles == 9);
    }
}

TEST_CASE("The same source and options give a byte-identical file", "[Encode_12]")
{
    const ScratchFolder first, second;
    const IrisSlide::LayerSize size {.width = 2300, .height = 2100};
    const auto a = encode(size, first.path), b = encode(size, second.path);
    const auto bytes_a = bytes_of(a.file), bytes_b = bytes_of(b.file);
    REQUIRE_FALSE(bytes_a.empty());
    CHECK(bytes_a == bytes_b);
}

TEST_CASE("An AV1 slide is written, and the same source gives the same bytes at any concurrency", "[Encode_12][Encode_13]")
{
    const ScratchFolder first, second;
    const IrisSlide::LayerSize size {.width = 600, .height = 520};   // 3 x 3 tiles, then 2 x 2, then 1
    const auto a = encode(size, first.path, 0, 1, 2, IrisSlide::TILE_ENCODING_AV1);
    const auto b = encode(size, second.path, 0, 4, 2, IrisSlide::TILE_ENCODING_AV1);
    CHECK(a.file.filename() == "pattern.av1.iris");
    const auto bytes_a = bytes_of(a.file), bytes_b = bytes_of(b.file);
    REQUIRE_FALSE(bytes_a.empty());
    CHECK(bytes_a == bytes_b);
}

TEST_CASE("An effort above EFFORT_MAX, or a JPEG encode at any effort above EFFORT_MIN, is refused naming it", "[Encode_09][Encode_16]")
{
    // RTM Encode_16: effort is AV1's speed setting (D25); the JPEG path spends none.
    const ScratchFolder folder;
    IrisSlide::Encoder encoder;
    const auto source = [] { return std::make_unique<PatternSource>(IrisSlide::LayerSize{.width = 600, .height = 600}); };
    IrisSlide::EncoderDesc desc {.source = folder.path / "s.dcm", .destination = folder.path};
    desc.encoding = IrisSlide::TILE_ENCODING_AV1;
    desc.subsampling = IrisSlide::SUBSAMPLE_420;
    desc.effort = static_cast<IrisSlide::Effort>(IrisSlide::EFFORT_MAX + 1);
    CHECK_THAT(IrisSlide::create_encoder(desc, source(), encoder).message, ContainsSubstring("effort 7"));
    desc.encoding = IrisSlide::TILE_ENCODING_JPEG;
    desc.subsampling = IrisSlide::SUBSAMPLE_DEFAULT;
    desc.effort = static_cast<IrisSlide::Effort>(IrisSlide::EFFORT_MIN + 1);
    CHECK_THAT(IrisSlide::create_encoder(desc, source(), encoder).message, ContainsSubstring("effort 1") && ContainsSubstring("JPEG"));
}

TEST_CASE("An AV1 encode with chroma other than 4:2:0 is refused naming it", "[Encode_09][Encode_13]")
{
    const ScratchFolder folder;
    IrisSlide::Encoder encoder;
    IrisSlide::EncoderDesc desc {.source = folder.path / "s.dcm", .destination = folder.path};
    desc.encoding = IrisSlide::TILE_ENCODING_AV1;
    desc.subsampling = IrisSlide::SUBSAMPLE_444;
    const auto created = IrisSlide::create_encoder(desc, NO_CIPHER, std::make_unique<PatternSource>(IrisSlide::LayerSize{.width = 600, .height = 600}), encoder);
    CHECK_THAT(created.message, ContainsSubstring("444"));
    CHECK_THAT(created.message, ContainsSubstring("4:2:0"));
}

TEST_CASE("A slide whose decoded size is over 4x the budget encodes within the budget", "[Encode_11]")
{
    // Two workers, so frames are decoded in parallel: the case that once went over the budget
    // (decoding's scratch uncharged, Red first of 2a3488d).
    const ScratchFolder folder;
    const IrisSlide::LayerSize size {.width = 2300, .height = 20400};   // 9 x 80 tiles, 189 MB decoded
    constexpr std::uint64_t BUDGET = 44ull << 20;   // above the slide's working set, its streams' room included (ZStackBudget_27.10)
    constexpr std::uint32_t WORKERS = 2;
    STATIC_CHECK(std::uint64_t{9} * 80 * IrisSlide::TILE_BYTES > 4 * BUDGET);
    const auto done = encode(size, folder.path, BUDGET, WORKERS);
    INFO("peak " << done.peak_resident_bytes << " of " << BUDGET);
    CHECK(done.peak_resident_bytes <= BUDGET);
    CHECK(done.peak_resident_bytes > BUDGET / 4);   // the budget was charged, and used
}

TEST_CASE("An interrupted encode ends INTERRUPTED and leaves no file once dropped", "[Encode_09]")
{
    const ScratchFolder folder;
    IrisSlide::Encoder encoder;
    const IrisSlide::EncoderDesc desc {.source = folder.path / "s.dcm", .destination = folder.path, .concurrency = 1};
    REQUIRE(IrisSlide::create_encoder(desc, NO_CIPHER, std::make_unique<PatternSource>(IrisSlide::LayerSize{.width = 2300, .height = 20400}), encoder).succeeded());
    REQUIRE(IrisSlide::dispatch_encoder(encoder).succeeded());
    REQUIRE(IrisSlide::interrupt_encoder(encoder).succeeded());
    CHECK(wait_for(encoder).state == IrisSlide::EncoderState::INTERRUPTED);
    encoder.reset();
    CHECK(files_in(folder.path) == 0);
}

TEST_CASE("Dropping an active encoder stops it and leaves no file", "[Encode_09]")
{
    const ScratchFolder folder;
    IrisSlide::Encoder encoder;
    const IrisSlide::EncoderDesc desc {.source = folder.path / "s.dcm", .destination = folder.path, .concurrency = 1};
    REQUIRE(IrisSlide::create_encoder(desc, NO_CIPHER, std::make_unique<PatternSource>(IrisSlide::LayerSize{.width = 2300, .height = 20400}), encoder).succeeded());
    REQUIRE(IrisSlide::dispatch_encoder(encoder).succeeded());
    encoder.reset();
    CHECK(files_in(folder.path) == 0);
}

TEST_CASE("A tile that cannot be read fails the encode naming it, leaving no file", "[Encode_09]")
{
    const ScratchFolder folder;
    IrisSlide::Encoder encoder;
    const IrisSlide::EncoderDesc desc {.source = folder.path / "s.dcm", .destination = folder.path};
    REQUIRE(IrisSlide::create_encoder(desc, NO_CIPHER, std::make_unique<FailingSource>(IrisSlide::LayerSize{.width = 2300, .height = 2100}), encoder).succeeded());
    REQUIRE(IrisSlide::dispatch_encoder(encoder).succeeded());
    const auto ended = wait_for(encoder);
    CHECK(ended.state == IrisSlide::EncoderState::FAILED);
    CHECK_THAT(ended.error, ContainsSubstring("tile (2, 3)"));
    encoder.reset();
    CHECK(files_in(folder.path) == 0);
}

TEST_CASE("A dispatch that cannot make its file fails, and the encoder can still be interrupted and dropped", "[Encode_09]")
{
    const ScratchFolder folder;
    const auto gone = folder.path / "gone";
    std::filesystem::create_directories(gone);
    IrisSlide::Encoder encoder;
    const IrisSlide::EncoderDesc desc {.source = folder.path / "s.dcm", .destination = gone};
    REQUIRE(IrisSlide::create_encoder(desc, NO_CIPHER, std::make_unique<PatternSource>(IrisSlide::LayerSize{.width = 600, .height = 600}), encoder).succeeded());
    std::filesystem::remove(gone);
    CHECK(IrisSlide::dispatch_encoder(encoder).failed());
    IrisSlide::EncoderProgress progress;
    REQUIRE(IrisSlide::encoder_progress(encoder, progress).succeeded());
    CHECK(progress.state == IrisSlide::EncoderState::FAILED);
    CHECK(IrisSlide::interrupt_encoder(encoder).failed());   // refused by name: there is no active encode
    encoder.reset();
}

TEST_CASE("Completion order writes the tiles row order writes, in another order", "[Encode_12]")
{
    // CompletionOrder_47.24 (decided 2026-12-13): each tile written as it is made, for an encode the write limits. The file
    // is the same size and every tile of every layer reads back as row order's; only where each lies differs. The source
    // holds back its first tile, so completion order writes another of the finest layer's tiles before it, and row order none.
    const ScratchFolder rows, completion;
    const IrisSlide::LayerSize size {.width = 2300, .height = 2100};
    const auto a = encode(size, rows.path);
    const auto b = encode(size, completion.path, 0, std::max(LATE_WORKERS, std::thread::hardware_concurrency()), 2,
                          IrisSlide::TILE_ENCODING_JPEG, IrisSlide::TileWriteOrder::COMPLETION_ORDER,
                          std::make_unique<LateFirstTileSource>(size));
    CHECK(std::filesystem::file_size(a.file) == std::filesystem::file_size(b.file));
    const auto slide_a = IrisSlide::open_slide({.filePath = a.file.string()});
    const auto slide_b = IrisSlide::open_slide({.filePath = b.file.string()});
    REQUIRE(slide_a);
    REQUIRE(slide_b);
    IrisSlide::SlideInfo info;
    REQUIRE(IrisSlide::get_slide_info(slide_a, info).succeeded());
    std::size_t tiles = 0;
    for (std::uint32_t layer = 0; layer < info.extent.layers.size(); ++layer)
        for (std::uint32_t tile = 0; tile < info.extent.layers[layer].xTiles * info.extent.layers[layer].yTiles; ++tile) {
            const auto read_a = IrisSlide::read_slide_tile({.slide = slide_a, .layerIndex = layer, .tileIndex = tile, .desiredFormat = Iris::FORMAT_R8G8B8A8});
            const auto read_b = IrisSlide::read_slide_tile({.slide = slide_b, .layerIndex = layer, .tileIndex = tile, .desiredFormat = Iris::FORMAT_R8G8B8A8});
            REQUIRE(read_a);
            REQUIRE(read_b);
            REQUIRE(read_a->size() == read_b->size());
            CHECK(std::memcmp(read_a->data(), read_b->data(), read_a->size()) == 0);
            ++tiles;
        }
    CHECK(tiles == 1 + 4 + 9 + 25 + 81);
    const std::uint32_t finest = std::uint32_t(info.extent.layers.size()) - 1;
    const std::uint32_t finest_tiles = info.extent.layers[finest].xTiles * info.extent.layers[finest].yTiles;
    CHECK(first_stream(slide_a, finest, finest_tiles) == 0);
    CHECK(first_stream(slide_b, finest, finest_tiles) != 0);
}

TEST_CASE("One worker and every worker give the same bytes", "[Encode_12]")
{
    const ScratchFolder one, many;
    const IrisSlide::LayerSize size {.width = 2300, .height = 2100};
    const auto a = encode(size, one.path, 0, 1), b = encode(size, many.path);
    CHECK(bytes_of(a.file) == bytes_of(b.file));
}

TEST_CASE("Slides of one tile, one row and odd sizes get every layer down to one tile", "[Encode_10]")
{
    const std::vector<std::pair<IrisSlide::LayerSize, std::size_t>> cases {
        {{.width = 200, .height = 150}, 1}, {{.width = 5000, .height = 100}, 6}, {{.width = 257, .height = 257}, 2}};
    for (const auto& [size, layers] : cases) {
        const ScratchFolder folder;
        INFO(size.width << " x " << size.height);
        const auto done = encode(size, folder.path);
        const auto slide = IrisSlide::open_slide({.filePath = done.file.string()});
        REQUIRE(slide);
        IrisSlide::SlideInfo info;
        REQUIRE(IrisSlide::get_slide_info(slide, info).succeeded());
        CHECK(info.extent.layers.size() == layers);
        CHECK(info.extent.layers.front().xTiles == 1);
        CHECK(info.extent.layers.front().yTiles == 1);
    }
}

TEST_CASE("Measurements are written normalized to the lowest layer", "[Encode_10]")
{
    // 5 layers: the lowest is 16x smaller, so 0.25 um/px becomes 4 and 40x becomes 2.5x.
    const ScratchFolder folder;
    const auto done = encode({.width = 2300, .height = 2100}, folder.path);
    const auto slide = IrisSlide::open_slide({.filePath = done.file.string()});
    REQUIRE(slide);
    IrisSlide::SlideInfo info;
    REQUIRE(IrisSlide::get_slide_info(slide, info).succeeded());
    CHECK(info.metadata.micronsPerPixel == 4.0f);
    CHECK(info.metadata.magnification == 2.5f);
}

TEST_CASE("A derived tile is the reference reduction of the source, within JPEG's loss", "[Pyramid_02]")
{
    const ScratchFolder folder;
    const IrisSlide::LayerSize size {.width = 2300, .height = 2100};
    const auto done = encode(size, folder.path);
    PatternSource source(size);
    std::vector<std::vector<std::uint8_t>> tiles(9 * 9, std::vector<std::uint8_t>(IrisSlide::TILE_BYTES));
    for (std::uint32_t y = 0; y < 9; ++y)
        for (std::uint32_t x = 0; x < 9; ++x) source.read_tile(x, y, tiles[y * 9 + x]);
    std::vector<std::uint8_t> region(std::size_t{IrisSlide::REDUCE_REGION} * IrisSlide::REDUCE_REGION * RGBA), expected(IrisSlide::TILE_BYTES);
    IrisSlide::gather_region(size, 2, 1, [&tiles](std::uint32_t x, std::uint32_t y) {
        return std::span<const std::uint8_t>(tiles[y * 9 + x]); }, region);
    IrisSlide::reduce_2x_reference(region, expected);
    IrisSlide::whiten_beyond(IrisSlide::reduced(size), 2, 1, expected);
    const auto slide = IrisSlide::open_slide({.filePath = done.file.string()});
    REQUIRE(slide);
    const auto decoded = IrisSlide::read_slide_tile({.slide = slide, .layerIndex = 3, .tileIndex = 1 * 5 + 2,
                                                     .desiredFormat = Iris::FORMAT_R8G8B8A8});
    REQUIRE(decoded);
    const auto* got = static_cast<const std::uint8_t*>(decoded->data());
    double squared = 0;
    for (std::size_t i = 0; i < expected.size(); ++i)
        if (i % RGBA != 3) squared += (double(expected[i]) - got[i]) * (double(expected[i]) - got[i]);
    const double psnr = 10.0 * std::log10(255.0 * 255.0 / (squared / (expected.size() * 3 / 4)));
    INFO("PSNR " << psnr << " dB");
    CHECK(psnr >= JPEG_PSNR_FLOOR_DB);
}

TEST_CASE("A layer step of 4 writes every second 2x layer, down to one tile", "[Encode_10]")
{
    const ScratchFolder folder;
    const auto done = encode({.width = 2300, .height = 2100}, folder.path, 0, std::thread::hardware_concurrency(), 4);
    const auto slide = IrisSlide::open_slide({.filePath = done.file.string()});
    REQUIRE(slide);
    IrisSlide::SlideInfo info;
    REQUIRE(IrisSlide::get_slide_info(slide, info).succeeded());
    REQUIRE(info.extent.layers.size() == 3);
    const std::vector<std::uint32_t> across {1, 3, 9};
    const std::vector<float> scales {1.f, 4.f, 16.f};
    for (std::size_t l = 0; l < 3; ++l) {
        CHECK(info.extent.layers[l].xTiles == across[l]);
        CHECK(info.extent.layers[l].scale == scales[l]);
    }
    CHECK(info.metadata.micronsPerPixel == 4.0f);   // 0.25 um/px at the base, 16x smaller at the lowest
}

TEST_CASE("With a step of 4 a slide whose 2x chain ends on a skipped layer reduces once more", "[Encode_10]")
{
    // 257 pixels: 2 x 2 tiles, one tile after one 2x reduction, which a step of 4 skips.
    const ScratchFolder folder;
    const auto done = encode({.width = 257, .height = 257}, folder.path, 0, std::thread::hardware_concurrency(), 4);
    const auto slide = IrisSlide::open_slide({.filePath = done.file.string()});
    REQUIRE(slide);
    IrisSlide::SlideInfo info;
    REQUIRE(IrisSlide::get_slide_info(slide, info).succeeded());
    REQUIRE(info.extent.layers.size() == 2);
    CHECK(info.extent.layers.front().xTiles == 1);
    CHECK(info.extent.layers.front().scale == 1.f);
    CHECK(info.extent.layers.back().scale == 4.f);
}

TEST_CASE("A layer step that is not a power of two from 2 is refused naming it", "[Encode_09]")
{
    const ScratchFolder folder;
    IrisSlide::Encoder encoder;
    const IrisSlide::EncoderDesc desc {.source = folder.path / "s.dcm", .destination = folder.path, .layer_step = 3};
    CHECK_THAT(IrisSlide::create_encoder(desc, NO_CIPHER, std::make_unique<PatternSource>(IrisSlide::LayerSize{.width = 600, .height = 600}), encoder).message,
               ContainsSubstring("layer step 3"));
}

TEST_CASE("The caller's I2S pairs are written as METADATA_I2S with their version", "[Identity_07]")
{
    // D10 (decided 2026-11-25): the caller's pairs are the slide's one attributes block.
    const ScratchFolder folder;
    IrisSlide::Encoder encoder;
    IrisSlide::EncoderDesc desc {.source = folder.path / "s.dcm", .destination = folder.path};
    desc.attributes.type = IrisSlide::METADATA_I2S;
    desc.attributes.version = 1;   // I2S 0.1, packed major << 8 | minor (Q12)
    desc.attributes["Stain"] = u8"H&E";
    desc.attributes["ScanDate"] = u8"2026-11-27";
    desc.attributes["ScannerSite"] = u8"Nu\u00DFloch";   // "Nußloch": non-ASCII UTF-8, carried byte for byte
    REQUIRE(IrisSlide::create_encoder(desc, NO_CIPHER, std::make_unique<PatternSource>(IrisSlide::LayerSize{.width = 600, .height = 600}), encoder).succeeded());
    REQUIRE(IrisSlide::dispatch_encoder(encoder).succeeded());
    const auto done = wait_for(encoder);
    REQUIRE(done.state == IrisSlide::EncoderState::DONE);
    const auto slide = IrisSlide::open_slide({.filePath = done.file.string()});
    REQUIRE(slide);
    IrisSlide::SlideInfo info;
    REQUIRE(IrisSlide::get_slide_info(slide, info).succeeded());
    CHECK(info.metadata.attributes.type == IrisSlide::METADATA_I2S);
    CHECK(info.metadata.attributes.version == 1);
    CHECK(info.metadata.attributes.size() == 3);
    CHECK(info.metadata.attributes.at("Stain") == u8"H&E");
    CHECK(info.metadata.attributes.at("ScannerSite") == u8"Nu\u00DFloch");
}

TEST_CASE("Attributes IFE cannot hold, or an I2S claim with no version, are refused naming the pair", "[Identity_07]")
{
    const ScratchFolder folder;
    const auto refusal = [&folder](IrisSlide::Attributes attributes) {
        IrisSlide::Encoder encoder;
        IrisSlide::EncoderDesc desc {.source = folder.path / "s.dcm", .destination = folder.path, .attributes = std::move(attributes)};
        return IrisSlide::create_encoder(desc, NO_CIPHER, std::make_unique<PatternSource>(IrisSlide::LayerSize{.width = 600, .height = 600}), encoder).message;
    };
    IrisSlide::Attributes free_text;
    free_text.type = IrisSlide::METADATA_FREE_TEXT;
    free_text["Note"] = u8"x";
    CHECK_THAT(refusal(free_text), ContainsSubstring("METADATA_FREE_TEXT"));
    IrisSlide::Attributes unversioned;
    unversioned.type = IrisSlide::METADATA_I2S;
    unversioned["Stain"] = u8"H&E";
    CHECK_THAT(refusal(unversioned), ContainsSubstring("version 0"));
    IrisSlide::Attributes wide_key = unversioned;
    wide_key.version = 1;
    wide_key["St\xC3\xA4in"] = u8"x";
    CHECK_THAT(refusal(wide_key), ContainsSubstring("is not ASCII"));
    IrisSlide::Attributes bad_value = unversioned;
    bad_value.version = 1;
    bad_value["Stain"] = std::u8string(1, char8_t(0xC0));
    CHECK_THAT(refusal(bad_value), ContainsSubstring("UTF-8"));
}

namespace {
/// The keys of a slide's attributes block in the order its file holds them, cut by IFE's own
/// slice_attributes, since get_slide_info hands the pairs back in a hash map that keeps no order.
std::vector<std::string> written_keys(const std::filesystem::path& file)
{
    Iris::File::Parser parser;
    REQUIRE(Iris::File::create_parser({.filepath = file.string()}, parser).succeeded());
    const auto attributes = Iris::File::versioned_root(parser.data(), parser.size()).metadata_offset().attributes_offset();
    std::vector<Iris::File::AttributeSlice> slices;
    REQUIRE(Iris::File::slice_attributes(attributes, slices) == Iris::File::SliceError::NONE);
    std::vector<std::string> keys;
    for (const Iris::File::AttributeSlice& slice : slices)
        keys.emplace_back(reinterpret_cast<const char*>(slice.key), slice.key_size);
    return keys;
}
}   // namespace

TEST_CASE("The caller's I2S pairs are written in key order, the same bytes on every standard library", "[Identity_07]")
{
    // D40 (amended 2026-12-03): Attributes is a hash map, whose iteration order each standard
    // library sets its own way (libc++, libstdc++ and the MSVC STL), so the encoder writes the
    // pairs sorted by key. They go in out of key order, as the decode goldens' recipe passes them.
    const ScratchFolder folder;
    IrisSlide::Encoder encoder;
    IrisSlide::EncoderDesc desc {.source = folder.path / "s.dcm", .destination = folder.path};
    desc.attributes.type = IrisSlide::METADATA_I2S;
    desc.attributes.version = 1;   // I2S 0.1, packed major << 8 | minor (Q12)
    for (const char* key : {"DigitalImageIdentifier", "DigitalImageIdentifierIsPHI", "Manufacturer",
                            "ManufacturerModelName", "DeviceSerialNumber", "SoftwareVersions", "AcquisitionDateTime"})
        desc.attributes[key] = u8"TEST";
    REQUIRE(IrisSlide::create_encoder(desc, NO_CIPHER, std::make_unique<PatternSource>(IrisSlide::LayerSize{.width = 600, .height = 600}), encoder).succeeded());
    REQUIRE(IrisSlide::dispatch_encoder(encoder).succeeded());
    const auto done = wait_for(encoder);
    REQUIRE(done.state == IrisSlide::EncoderState::DONE);
    CHECK(written_keys(done.file) == std::vector<std::string>{"AcquisitionDateTime", "DeviceSerialNumber", "DigitalImageIdentifier",
                                                              "DigitalImageIdentifierIsPHI", "Manufacturer", "ManufacturerModelName",
                                                              "SoftwareVersions"});
}

// RTM Identity_04
// ClinicalStreamAppend_6.9 (decided 2026-11-30, Q6): the caller's clinical stream, appended byte
// for byte to a slide already written, in place, and read back through IFE's lifted file, whose
// clinical_encodings is the one enumeration of it (no copy in Iris-Headers). The test patient is
// made up.
namespace {
using Iris::File::constants::ClinicalEncodings;

constexpr std::string_view TEST_PATIENT =
    R"({"resourceType":"Patient","identifier":[{"type":{"coding":[{"system":"http://terminology.hl7.org/CodeSystem/v2-0203","code":"MR"}]},"value":"MRN-0000001"}],"name":[{"family":"PATIENT","given":["Test"]}]})";

IrisSlide::ClinicalAppendDesc patient_desc(const std::filesystem::path& slide)
{
    return {.slide = slide, .encoding = ClinicalEncodings::CLINICAL_FHIR_JSON, .stream = std::string(TEST_PATIENT)};
}

/// The message @p desc's append is refused with, or "(not refused)".
std::string refusal(const IrisSlide::ClinicalAppendDesc& desc)
{
    try {
        IrisSlide::append_clinical_stream(desc);
    } catch (const std::invalid_argument& refused) {
        return refused.what();
    }
    return "(not refused)";
}

/// What IFE lifts from @p slide: its clinical stream's range and encoding among the rest.
Iris::File::Abstraction::File lifted(const std::filesystem::path& slide)
{
    Iris::File::Parser parser;
    REQUIRE(Iris::File::create_parser({.filepath = slide}, parser).succeeded());
    Iris::File::Abstraction::File file;
    REQUIRE(parser.abstract_file_structure(file).succeeded());
    return file;
}
}  // namespace

TEST_CASE("A clinical stream appended to a slide reads back where it was written, the slide's tiles unchanged", "[Identity_04]")
{
    const ScratchFolder folder;
    const auto done = encode({.width = 600, .height = 600}, folder.path);
    const auto before = bytes_of(done.file);
    IrisSlide::append_clinical_stream(patient_desc(done.file));
    REQUIRE(IrisSlide::validate_slide({.filePath = done.file.string()}).succeeded());
    const Iris::File::Abstraction::File file = lifted(done.file);
    CHECK(file.clinicalEncoding == static_cast<std::uint8_t>(ClinicalEncodings::CLINICAL_FHIR_JSON));
    REQUIRE(file.clinicalSize == TEST_PATIENT.size());
    const auto after = bytes_of(done.file);
    REQUIRE(file.clinicalOffset + file.clinicalSize == after.size());
    CHECK(std::string(after.begin() + static_cast<std::ptrdiff_t>(file.clinicalOffset), after.end()) == TEST_PATIENT);
    // Only the header's size and revision and METADATA's pointer change before the old end: every
    // tile byte is where it was.
    REQUIRE(after.size() > before.size());
    std::size_t changed = 0;
    for (std::size_t i = 0; i < before.size(); ++i) changed += before[i] != after[i];
    CHECK(changed <= 8 + 4 + 8);
    const auto slide = IrisSlide::open_slide({.filePath = done.file.string()});
    REQUIRE(slide);
    IrisSlide::SlideInfo info;
    REQUIRE(IrisSlide::get_slide_info(slide, info).succeeded());
    CHECK(info.metadata.micronsPerPixel == 1.0f);   // 3 layers: 0.25 um/px at the lowest, 4x smaller
}

TEST_CASE("A slide with no clinical stream has none", "[Identity_04]")
{
    const ScratchFolder folder;
    const auto done = encode({.width = 600, .height = 600}, folder.path);
    const Iris::File::Abstraction::File file = lifted(done.file);
    CHECK(file.clinicalSize == 0);
    CHECK(file.clinicalEncoding == static_cast<std::uint8_t>(ClinicalEncodings::CLINICAL_UNDEFINED));
    CHECK(file.clinicalOffset == Iris::File::constants::NULL_OFFSET);
}

// RTM Api_10
// ClinicalStreamRead_6.10: the stream a reader gets back through the public call, with the
// encoding the file declares, as the bytes the append wrote.
TEST_CASE("A slide's clinical stream is got as the file stores it, with its encoding", "[Api_10]")
{
    const ScratchFolder folder;
    const auto done = encode({.width = 600, .height = 600}, folder.path);
    {
        // A slide with no stream: a success, with no bytes and the encoding undefined.
        const auto slide = IrisSlide::open_slide({.filePath = done.file.string()});
        REQUIRE(slide);
        IrisSlide::ClinicalStreamInfo none {.encoding = ClinicalEncodings::CLINICAL_HL7_V2};
        REQUIRE(IrisSlide::get_clinical_stream(slide, none).succeeded());
        CHECK(none.encoding == ClinicalEncodings::CLINICAL_UNDEFINED);
        CHECK_FALSE(none.stream);
    }
    IrisSlide::append_clinical_stream(patient_desc(done.file));
    const auto slide = IrisSlide::open_slide({.filePath = done.file.string()});
    REQUIRE(slide);
    IrisSlide::ClinicalStreamInfo info;
    REQUIRE(IrisSlide::get_clinical_stream(slide, info).succeeded());
    CHECK(info.encoding == ClinicalEncodings::CLINICAL_FHIR_JSON);
    REQUIRE(info.stream);
    CHECK(std::string_view(static_cast<const char*>(info.stream->data()), info.stream->size()) == TEST_PATIENT);
    // No slide is refused naming it, and leaves the info as it was.
    IrisSlide::ClinicalStreamInfo kept {.encoding = ClinicalEncodings::CLINICAL_HL7_V2};
    const Iris::Result refused = IrisSlide::get_clinical_stream(nullptr, kept);
    CHECK(refused.failed());
    CHECK_THAT(refused.message, ContainsSubstring("no slide was given"));
    CHECK(kept.encoding == ClinicalEncodings::CLINICAL_HL7_V2);
}

// RTM Api_10
// The refusals get_clinical_stream makes of a slide that opens: its clinical block damaged in the
// test, through IFE's generated field offsets and a writable Iris::Memory mapping.
namespace {
using ClinicalBlock = Iris::File::blocks::CLINICAL_METADATA;

/// @p slide with the field at @p field of its clinical block set to @p value.
template <typename T>
void damage_clinical(const std::filesystem::path& slide, std::size_t field, T value)
{
    const Iris::File::Offset block = lifted(slide).clinicalOffset - ClinicalBlock::header_size;
    Iris::Memory memory;
    REQUIRE(Iris::create_memory({.capacity = std::filesystem::file_size(slide), .filepath = slide}, memory).succeeded());
    Iris::File::store<T>(memory.base() + block + field, value);
    memory.close();
}

/// The refusal get_clinical_stream gives for @p slide, checked to leave the info as it was.
std::string clinical_refusal(const std::filesystem::path& slide)
{
    const auto opened = IrisSlide::open_slide({.filePath = slide.string()});
    REQUIRE(opened);
    IrisSlide::ClinicalStreamInfo kept {.encoding = ClinicalEncodings::CLINICAL_HL7_V2};
    const Iris::Result got = IrisSlide::get_clinical_stream(opened, kept);
    CHECK(got.failed());
    CHECK(got.domain == Iris::Domain::IRIS_SLIDE);
    CHECK(kept.encoding == ClinicalEncodings::CLINICAL_HL7_V2);
    CHECK_FALSE(kept.stream);
    return got.message;
}
}  // namespace

TEST_CASE("A clinical stream in an encoding IFE does not define is refused, naming the value", "[Api_10]")
{
    const ScratchFolder folder;
    const auto done = encode({.width = 600, .height = 600}, folder.path);
    IrisSlide::append_clinical_stream(patient_desc(done.file));
    damage_clinical<std::uint8_t>(done.file, ClinicalBlock::offset::ENCODING, 9);
    CHECK_THAT(clinical_refusal(done.file), ContainsSubstring("clinical encoding 9"));
}

TEST_CASE("A slide whose clinical stream runs past the file is refused at open, so no stream past it is handed out", "[Api_10]")
{
    const ScratchFolder folder;
    const auto done = encode({.width = 600, .height = 600}, folder.path);
    IrisSlide::append_clinical_stream(patient_desc(done.file));
    damage_clinical<std::uint32_t>(done.file, ClinicalBlock::offset::COUNT, 0xFFFFFFFFu);
    const Iris::Result validated = IrisSlide::validate_slide({.filePath = done.file.string()});
    CHECK(validated.failed());
    CHECK(validated.domain == Iris::Domain::IRIS_FILE_EXTENSION);   // IFE's refusal as IFE returned it (D12)
    CHECK_FALSE(IrisSlide::open_slide({.filePath = done.file.string()}));
}

TEST_CASE("An append that cannot be made is refused naming why, and leaves the slide as it was", "[Identity_04]")
{
    const ScratchFolder folder;
    const auto done = encode({.width = 600, .height = 600}, folder.path);
    const auto before = bytes_of(done.file);
    auto empty = patient_desc(done.file);
    empty.stream.clear();
    CHECK_THAT(refusal(empty), ContainsSubstring("empty"));
    auto undefined = patient_desc(done.file);
    undefined.encoding = ClinicalEncodings::CLINICAL_UNDEFINED;
    CHECK_THAT(refusal(undefined), ContainsSubstring("names no serialization"));
    auto unknown = patient_desc(done.file);
    unknown.encoding = static_cast<ClinicalEncodings>(9);
    CHECK_THAT(refusal(unknown), ContainsSubstring("clinical encoding 9"));
    CHECK_THAT(refusal(patient_desc(folder.path / "absent.iris")), ContainsSubstring("could not be read"));
    CHECK(bytes_of(done.file) == before);
    // A slide has one clinical stream: a slide that has one takes no second.
    IrisSlide::append_clinical_stream(patient_desc(done.file));
    const auto once = bytes_of(done.file);
    CHECK_THAT(refusal(patient_desc(done.file)), ContainsSubstring("already carries a clinical stream"));
    CHECK(bytes_of(done.file) == once);
}
