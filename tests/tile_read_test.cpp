// RTM Api_04, Api_07, Decode_08
// TileRead_12.6 (ARCHITECTURE D29): read_tile and get_tile_read_info; GetTile_34.1 (D30): get_tile. The
// slides are written through IFE's Builder in the test: one layer of two tiles, the second not encoded
// (NULL_TILE), at a tile length of 128 or 256, as JPEG or AV1, and a Z-stack of three planes.
#include <array>
#include <cstdint>
#include <filesystem>
#include <future>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <turbojpeg.h>

#include "IFE_Builder.hpp"
#include "IrisBuffer.hpp"
#include "IrisCore.hpp"
#include "IrisSlideAv1Tiles.hpp"
#include "IrisSlideCore.hpp"
#include "IrisSlideGeometry.hpp"
#include "IrisSlideTiles.hpp"
#include "aom_support.hpp"
#include "encoder_test_support.hpp"

using Catch::Matchers::ContainsSubstring;

namespace {
constexpr std::uint32_t HALF_LENGTH = 128;
constexpr std::uint32_t IFE_DEFAULT_LENGTH = 256;   // IFE's TILE_LENGTH when a file stores none or 0
constexpr std::uint16_t STACK = 3;
constexpr std::uint32_t ODD_SHORT = 255, ODD_LONG = 257;
constexpr std::uint8_t GREY = 128;
constexpr int GREY_LOSS = 2;   // a flat grey through either codec
using Stream = std::vector<std::uint8_t>;

Stream grey_jpeg(std::uint32_t length)
{
    const std::vector<std::uint8_t> rgb(std::size_t{length} * length * IrisSlide::RGB_BYTES, GREY);
    const std::unique_ptr<void, decltype(&tj3Destroy)> handle(tj3Init(TJINIT_COMPRESS), &tj3Destroy);
    REQUIRE(handle);
    REQUIRE(tj3Set(handle.get(), TJPARAM_QUALITY, IrisSlide::QUALITY_DEFAULT) == 0);
    REQUIRE(tj3Set(handle.get(), TJPARAM_SUBSAMP, TJSAMP_444) == 0);
    unsigned char* out = nullptr;
    std::size_t size = 0;
    REQUIRE(tj3Compress8(handle.get(), rgb.data(), int(length), 0, int(length), TJPF_RGB, &out, &size) == 0);
    const std::unique_ptr<void, decltype(&tj3Free)> owned(out, &tj3Free);
    return {out, out + size};
}
Stream grey_av1(std::uint32_t length)
{
    return aom_test::foreign_stream({"grey", length, AOM_IMG_FMT_I420, 0, AOM_CICP_MC_BT_601, AOM_CR_FULL_RANGE, ""});
}
/// Three planes, plane p flat at LEVEL_STEP * (p + 1).
constexpr std::uint8_t LEVEL_STEP = 60;
Stream stack_av1()
{
    std::vector<std::vector<std::uint8_t>> planes;
    for (std::uint16_t p = 0; p < STACK; ++p) planes.emplace_back(IrisSlide::TILE_BYTES, std::uint8_t(LEVEL_STEP * (p + 1)));
    const std::vector<std::span<const std::uint8_t>> spans(planes.begin(), planes.end());
    return IrisSlide::encode_av1_tile(spans, IrisSlide::QUALITY_DEFAULT);
}

/// A slide of one layer, two tiles across: @p stream, then a NULL_TILE.
std::filesystem::path write_slide(const std::filesystem::path& folder, Iris::Encoding encoding, std::uint16_t length,
                                  const Stream& stream, std::uint16_t planes = 1)
{
    using namespace Iris::File::Serialization;
    const std::filesystem::path path = folder / "tiles.iris";
    constexpr std::uint32_t ACROSS = 2;
    auto builder = Iris::File::Builder::create({.filepath = path, .tile_frames = planes > 1});
    builder.set_tile_table({.encoding = encoding, .format = Iris::FORMAT_R8G8B8A8,
                            .extent = {.width = ACROSS * length, .height = length, .layers = {{.xTiles = ACROSS, .yTiles = 1}}},
                            .planes = {planes}, .tileLength = length});
    builder.append_tile(0, 0, reinterpret_cast<const Iris::File::BYTE*>(stream.data()), stream.size(), planes > 1 ? planes : 0);
    builder.append_null_tile(0, 1);
    const Iris::File::Offset offsets_at = builder->append(TileOffsetsCreateInfo {.entries = builder.tile_offsets()});
    const Iris::File::Offset extents_at = builder->append(LayerExtentsCreateInfo {
        .entries = {{.X_TILES = ACROSS, .Y_TILES = 1, .SCALE = 1.F, .Z_PLANES = planes}}});
    const Iris::File::Offset table = builder->append(TileTableCreateInfo {
        .ENCODING = static_cast<Iris::File::constants::TileEncodings>(encoding),
        .FORMAT = Iris::File::constants::PixelFormats::FORMAT_R8G8B8A8,
        .TILE_OFFSETS_OFFSET = offsets_at, .LAYER_EXTENTS_OFFSET = extents_at,
        .X_EXTENT = ACROSS * length, .Y_EXTENT = length, .TILE_LENGTH = length});
    builder.finalize({.tileTable = table, .metadata = builder->append(MetadataCreateInfo {})});
    return path;
}
IrisSlide::Slide open(const std::filesystem::path& path)
{
    IrisSlide::Slide slide = IrisSlide::open_slide({.filePath = path.string()});
    REQUIRE(slide);
    return slide;
}
const std::uint8_t* bytes_of(const Iris::Buffer& pixels) { return static_cast<const std::uint8_t*>(pixels->data()); }
} // namespace

TEST_CASE("A tile is read at the file's tile length, JPEG and AV1, and the call says what it wrote", "[Api_04][Decode_08]")
{
    const auto encoding = GENERATE(Iris::TILE_ENCODING_JPEG, Iris::TILE_ENCODING_AV1);
    // Odd lengths too: 4:2:0 chroma is then (length + 1) / 2 samples across.
    const auto length = GENERATE(HALF_LENGTH, ODD_SHORT, IrisSlide::RECUT_TILE, ODD_LONG);
    const encoder_test::ScratchFolder folder;
    const auto slide = open(write_slide(folder.path, encoding, std::uint16_t(length),
                                        encoding == Iris::TILE_ENCODING_JPEG ? grey_jpeg(length) : grey_av1(length)));
    IrisSlide::TileReadInfo before, info;
    const IrisSlide::TileReadDesc desc {.slide = slide, .format = Iris::FORMAT_R8G8B8};
    REQUIRE(IrisSlide::get_tile_read_info(desc, before).succeeded());
    Iris::Buffer pixels;
    const Iris::Result read = IrisSlide::read_tile(desc, pixels, info);
    INFO(read.message);
    REQUIRE(read.succeeded());
    CHECK(info.length == length);
    CHECK(info.format == Iris::FORMAT_R8G8B8);
    CHECK(info.bytes == std::size_t{length} * length * IrisSlide::RGB_BYTES);
    CHECK(info.encoding == encoding);
    CHECK(info.z_plane == 0);
    CHECK(info.z_planes == 1);
    CHECK(info.scale == 1.F);
    CHECK(before == info);   // the size is known before the read
    REQUIRE(pixels);
    REQUIRE(pixels->size() == info.bytes);
    int worst = 0;
    for (std::size_t i = 0; i < info.bytes; ++i) worst = std::max(worst, std::abs(int(bytes_of(pixels)[i]) - int(GREY)));
    CHECK(worst <= GREY_LOSS);
    // The earlier call reads the same tile at the same length.
    const Iris::Buffer earlier = IrisSlide::read_slide_tile({.slide = slide, .desiredFormat = Iris::FORMAT_R8G8B8});
    REQUIRE(earlier);
    REQUIRE(earlier->size() == info.bytes);
    CHECK(std::equal(bytes_of(pixels), bytes_of(pixels) + info.bytes, bytes_of(earlier)));
}

TEST_CASE("A Z-stacked tile is read at the plane named, and at the middle one when none is", "[Api_04]")
{
    const encoder_test::ScratchFolder folder;
    const auto slide = open(write_slide(folder.path, Iris::TILE_ENCODING_AV1, IrisSlide::RECUT_TILE, stack_av1(), STACK));
    const auto level_at = [&slide](std::uint16_t plane, IrisSlide::TileReadInfo& info) {
        Iris::Buffer pixels;
        const Iris::Result read = IrisSlide::read_tile({.slide = slide, .z_plane = plane}, pixels, info);
        INFO(read.message);
        REQUIRE(read.succeeded());
        return int(bytes_of(pixels)[0]);
    };
    IrisSlide::TileReadInfo info;
    for (std::uint16_t plane = 0; plane < STACK; ++plane) {
        CHECK(std::abs(level_at(plane, info) - LEVEL_STEP * (plane + 1)) <= GREY_LOSS);
        CHECK(info.z_plane == plane);
        CHECK(info.z_planes == STACK);
    }
    CHECK(std::abs(level_at(IrisSlide::Z_PLANE_SHOWN, info) - LEVEL_STEP * 2) <= GREY_LOSS);
    CHECK(info.z_plane == STACK / 2);
    Iris::Buffer pixels;
    const Iris::Result beyond = IrisSlide::read_tile({.slide = slide, .z_plane = STACK}, pixels, info);
    REQUIRE(beyond.failed());
    CHECK(beyond.domain == Iris::Domain::IRIS_SLIDE);
    CHECK(beyond.code_as<IrisSlide::SlideError>() == IrisSlide::SlideError::TILE_UNREADABLE);
    CHECK_THAT(beyond.message, ContainsSubstring("focal plane 3") && ContainsSubstring("carries 3"));
}

TEST_CASE("A tile read fills the caller's buffer, and refuses one too small naming both sizes", "[Api_04][Decode_04]")
{
    const encoder_test::ScratchFolder folder;
    const auto slide = open(write_slide(folder.path, Iris::TILE_ENCODING_JPEG, HALF_LENGTH, grey_jpeg(HALF_LENGTH)));
    const IrisSlide::TileReadDesc desc {.slide = slide};
    IrisSlide::TileReadInfo info;
    REQUIRE(IrisSlide::get_tile_read_info(desc, info).succeeded());
    Iris::Buffer mine = Iris::Create_strong_buffer(info.bytes);
    const Iris::Buffer same = mine;
    REQUIRE(IrisSlide::read_tile(desc, mine, info).succeeded());
    CHECK(mine == same);
    CHECK(mine->size() == info.bytes);
    Iris::Buffer small = Iris::Create_strong_buffer(info.bytes - 1);
    const Iris::Result refused = IrisSlide::read_tile(desc, small, info);
    REQUIRE(refused.failed());
    CHECK_THAT(refused.message, ContainsSubstring(std::to_string(info.bytes)) && ContainsSubstring(std::to_string(info.bytes - 1)));
}

TEST_CASE("A tile that is not encoded is a value: no focal planes, no bytes and no pixels", "[Api_04]")
{
    const encoder_test::ScratchFolder folder;
    const auto slide = open(write_slide(folder.path, Iris::TILE_ENCODING_JPEG, HALF_LENGTH, grey_jpeg(HALF_LENGTH)));
    IrisSlide::TileReadInfo info;
    Iris::Buffer pixels;
    REQUIRE(IrisSlide::read_tile({.slide = slide, .tile = 1}, pixels, info).succeeded());
    CHECK(info.z_planes == 0);
    CHECK(info.bytes == 0);
    CHECK(info.length == HALF_LENGTH);
    CHECK(info.global_index == 1);
    CHECK_FALSE(pixels);
}

TEST_CASE("A tile that cannot be read fails with who refused it", "[Api_04]")
{
    const encoder_test::ScratchFolder folder;
    const auto slide = open(write_slide(folder.path, Iris::TILE_ENCODING_JPEG, IrisSlide::RECUT_TILE, grey_jpeg(HALF_LENGTH)));
    IrisSlide::TileReadInfo info;
    Iris::Buffer pixels;
    const Iris::Result absent = IrisSlide::read_tile({.slide = slide, .tile = 2}, pixels, info);
    REQUIRE(absent.failed());
    CHECK(absent.domain == Iris::Domain::IRIS_FILE_EXTENSION);   // IFE's own failure (D12)
    const Iris::Result no_slide = IrisSlide::read_tile({}, pixels, info);
    REQUIRE(no_slide.failed());
    CHECK(no_slide.code_as<IrisSlide::SlideError>() == IrisSlide::SlideError::TILE_UNREADABLE);
    // The file declares 256 and the stream is 128.
    const Iris::Result mismatch = IrisSlide::read_tile({.slide = slide}, pixels, info);
    REQUIRE(mismatch.failed());
    CHECK(mismatch.code_as<IrisSlide::SlideError>() == IrisSlide::SlideError::TILE_UNREADABLE);
    CHECK_THAT(mismatch.message, ContainsSubstring("128") && ContainsSubstring("256"));
    const Iris::Result layout = IrisSlide::read_tile({.slide = slide, .format = Iris::FORMAT_UNDEFINED}, pixels, info);
    REQUIRE(layout.failed());
    CHECK_THAT(layout.message, ContainsSubstring("format 0"));
}

TEST_CASE("A tile length above the largest read is refused before anything is allocated", "[Api_04][Decode_08]")
{
    const encoder_test::ScratchFolder folder;
    constexpr std::uint16_t HUGE_LENGTH = IrisSlide::TILE_LENGTH_MAX + 1;
    const auto slide = open(write_slide(folder.path, Iris::TILE_ENCODING_JPEG, HUGE_LENGTH, grey_jpeg(HALF_LENGTH)));
    IrisSlide::TileReadInfo info;
    const Iris::Result refused = IrisSlide::get_tile_read_info({.slide = slide}, info);
    REQUIRE(refused.failed());
    CHECK_THAT(refused.message, ContainsSubstring(std::to_string(HUGE_LENGTH)) && ContainsSubstring(std::to_string(IrisSlide::TILE_LENGTH_MAX)));
    Iris::Buffer pixels;
    const Iris::Result read = IrisSlide::read_tile({.slide = slide}, pixels, info);
    REQUIRE(read.failed());
    CHECK_FALSE(pixels);   // refused before anything was allocated
}

TEST_CASE("A stored tile length of zero reads as IFE's default, so dav1d's frame size limit is never zero", "[Api_04][Decode_08]")
{
    // Records IFE's behaviour (0 means the 1.0 default, 256): dav1d reads a limit of 0 as no limit,
    // so the AV1 decode relies on the length reaching it being at least 1.
    const encoder_test::ScratchFolder folder;
    constexpr std::uint16_t NO_LENGTH = 0;
    const auto slide = open(write_slide(folder.path, Iris::TILE_ENCODING_JPEG, NO_LENGTH, grey_jpeg(IFE_DEFAULT_LENGTH)));
    IrisSlide::TileReadInfo info;
    REQUIRE(IrisSlide::get_tile_read_info({.slide = slide}, info).succeeded());
    CHECK(info.length == IFE_DEFAULT_LENGTH);
}

TEST_CASE("A JPEG tile whose frame claims several focal planes is refused naming the count", "[Api_04]")
{
    const encoder_test::ScratchFolder folder;
    const auto slide = open(write_slide(folder.path, Iris::TILE_ENCODING_JPEG, HALF_LENGTH, grey_jpeg(HALF_LENGTH), STACK));
    IrisSlide::TileReadInfo info;
    const Iris::Result refused = IrisSlide::get_tile_read_info({.slide = slide, .z_plane = 1}, info);
    REQUIRE(refused.failed());
    CHECK_THAT(refused.message, ContainsSubstring("3 focal planes") && ContainsSubstring("one stream is one plane"));
}

TEST_CASE("A tile's stream is got as the file stores it, in place, with what read_tile's info says of the tile", "[Api_07]")
{
    const auto encoding = GENERATE(Iris::TILE_ENCODING_JPEG, Iris::TILE_ENCODING_AV1);
    const Stream stored = encoding == Iris::TILE_ENCODING_JPEG ? grey_jpeg(HALF_LENGTH) : grey_av1(HALF_LENGTH);
    const encoder_test::ScratchFolder folder;
    const auto slide = open(write_slide(folder.path, encoding, HALF_LENGTH, stored));
    // A format and a focal plane read_tile would refuse: get_tile decodes nothing, so it reads neither.
    const IrisSlide::TileReadDesc desc {.slide = slide, .z_plane = STACK, .format = Iris::FORMAT_UNDEFINED};
    IrisSlide::TileGetInfo got;
    const Iris::Result result = IrisSlide::get_tile(desc, got);
    INFO(result.message);
    REQUIRE(result.succeeded());
    REQUIRE(got.stream);
    CHECK(got.stream->get_strength() == Iris::REFERENCE_WEAK);
    REQUIRE(got.bytes == stored.size());
    REQUIRE(got.stream->size() == stored.size());
    CHECK(std::equal(stored.begin(), stored.end(), bytes_of(got.stream)));
    IrisSlide::TileReadInfo read;
    REQUIRE(IrisSlide::get_tile_read_info({.slide = slide}, read).succeeded());
    CHECK(got.length == read.length);
    CHECK(got.encoding == read.encoding);
    CHECK(got.z_planes == read.z_planes);
    CHECK(got.scale == read.scale);
    CHECK(got.global_index == read.global_index);
    // In place: a second call wraps the same mapped bytes, where a copy would be a new block.
    IrisSlide::TileGetInfo again;
    REQUIRE(IrisSlide::get_tile(desc, again).succeeded());
    CHECK(again.stream->data() == got.stream->data());
}

TEST_CASE("A Z-stacked tile is got as one stream carrying every focal plane", "[Api_07]")
{
    const Stream stored = stack_av1();
    const encoder_test::ScratchFolder folder;
    const auto slide = open(write_slide(folder.path, Iris::TILE_ENCODING_AV1, IrisSlide::RECUT_TILE, stored, STACK));
    IrisSlide::TileGetInfo got;
    REQUIRE(IrisSlide::get_tile({.slide = slide}, got).succeeded());
    CHECK(got.z_planes == STACK);
    REQUIRE(got.bytes == stored.size());
    CHECK(std::equal(stored.begin(), stored.end(), bytes_of(got.stream)));
}

TEST_CASE("A tile that is not encoded is got as a value: no stream, no bytes and no focal planes", "[Api_07]")
{
    const encoder_test::ScratchFolder folder;
    const auto slide = open(write_slide(folder.path, Iris::TILE_ENCODING_JPEG, HALF_LENGTH, grey_jpeg(HALF_LENGTH)));
    IrisSlide::TileGetInfo got;
    REQUIRE(IrisSlide::get_tile({.slide = slide, .tile = 1}, got).succeeded());
    CHECK_FALSE(got.stream);
    CHECK(got.bytes == 0);
    CHECK(got.z_planes == 0);
    CHECK(got.length == HALF_LENGTH);
    CHECK(got.global_index == 1);
}

TEST_CASE("A tile that cannot be got fails as read_tile does and leaves the info unchanged", "[Api_07]")
{
    const encoder_test::ScratchFolder folder;
    const auto slide = open(write_slide(folder.path, Iris::TILE_ENCODING_JPEG, HALF_LENGTH, grey_jpeg(HALF_LENGTH)));
    constexpr std::uint64_t MARK = 77;
    IrisSlide::TileGetInfo got {.length = HALF_LENGTH, .global_index = MARK};
    const Iris::Result absent = IrisSlide::get_tile({.slide = slide, .tile = 2}, got);
    REQUIRE(absent.failed());
    CHECK(absent.domain == Iris::Domain::IRIS_FILE_EXTENSION);   // IFE's own failure (D12)
    CHECK(got.global_index == MARK);
    CHECK_FALSE(got.stream);
    const Iris::Result no_slide = IrisSlide::get_tile({}, got);
    REQUIRE(no_slide.failed());
    CHECK(no_slide.code_as<IrisSlide::SlideError>() == IrisSlide::SlideError::TILE_UNREADABLE);
    constexpr std::uint16_t HUGE_LENGTH = IrisSlide::TILE_LENGTH_MAX + 1;
    const encoder_test::ScratchFolder huge_folder;
    const auto huge = open(write_slide(huge_folder.path, Iris::TILE_ENCODING_JPEG, HUGE_LENGTH, grey_jpeg(HALF_LENGTH)));
    const Iris::Result too_long = IrisSlide::get_tile({.slide = huge}, got);
    REQUIRE(too_long.failed());
    CHECK_THAT(too_long.message, ContainsSubstring(std::to_string(HUGE_LENGTH)));
    CHECK(got.global_index == MARK);
    // A JPEG tile whose frame claims several focal planes, which one JPEG stream cannot carry.
    const encoder_test::ScratchFolder framed_folder;
    const auto framed = open(write_slide(framed_folder.path, Iris::TILE_ENCODING_JPEG, HALF_LENGTH, grey_jpeg(HALF_LENGTH), STACK));
    const Iris::Result several = IrisSlide::get_tile({.slide = framed}, got);
    REQUIRE(several.failed());
    CHECK_THAT(several.message, ContainsSubstring("3 focal planes") && ContainsSubstring("one stream is one plane"));
    CHECK(got.global_index == MARK);
}

TEST_CASE("Tiles read from several threads at once give what one thread reads", "[Api_04]")
{
    constexpr int THREADS = 8, ROUNDS = 16;
    const encoder_test::ScratchFolder folder;
    const auto slide = open(write_slide(folder.path, Iris::TILE_ENCODING_AV1, IrisSlide::RECUT_TILE, stack_av1(), STACK));
    const auto read = [&slide](std::uint16_t plane) {
        Iris::Buffer pixels;
        IrisSlide::TileReadInfo info;
        const Iris::Result result = IrisSlide::read_tile({.slide = slide, .z_plane = plane}, pixels, info);
        return result.succeeded() ? std::vector<std::uint8_t>(bytes_of(pixels), bytes_of(pixels) + info.bytes) : std::vector<std::uint8_t> {};
    };
    std::array<std::vector<std::uint8_t>, STACK> alone;
    for (std::uint16_t p = 0; p < STACK; ++p) alone[p] = read(p);
    std::vector<std::future<int>> threads;
    for (int t = 0; t < THREADS; ++t)
        threads.push_back(std::async(std::launch::async, [&read, &alone, t] {
            int differ = 0;
            for (int r = 0; r < ROUNDS; ++r) differ += read(std::uint16_t((t + r) % STACK)) != alone[std::size_t((t + r) % STACK)];
            return differ;
        }));
    int differ = 0;
    for (auto& thread : threads) differ += thread.get();
    CHECK_FALSE(alone[0].empty());
    CHECK(differ == 0);
}
