// RTM Api_08
// SlideCipher_36.8: get_cipher and read_tile_indices, the calls an engine reads a slide's
// ONNX model, VQ codebook and tiles' VQ indices through. Until the slide's CIPHER block carries them
// they are read from two files beside the slide, `<slide>.onnx` and `<slide>.bin` (version 2), which
// the calls' contract hides. The slide is written through IFE's Builder in the test, one layer of two
// tiles at a tile length of 128 (32 x 32 cells); the sidecars are written beside it.
#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <span>
#include <string>
#include <vector>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include "IFE_Builder.hpp"
#include "IrisBuffer.hpp"
#include "IrisSlideCore.hpp"
#include "IrisSlideTiles.hpp"

using Catch::Matchers::ContainsSubstring;
using Iris::File::constants::CipherStreams;
using Iris::File::constants::CodebookDtypes;
using Iris::File::constants::CodebookRoles;
using Iris::File::constants::ModelContracts;

namespace {

constexpr std::uint16_t LENGTH = 128;
constexpr std::uint32_t ACROSS = 2;
constexpr std::uint32_t CELLS = (LENGTH / 4) * (LENGTH / 4);
constexpr std::uint32_t ENTRIES = 3;
constexpr std::uint16_t VALUES = 48;
constexpr float SCALE = 0.5F;

/// A folder of its own, removed with everything in it when the test leaves.
struct Folder {
    std::filesystem::path path = std::filesystem::temp_directory_path() /
                                 ("IrisSlideTest_cipher_" + std::to_string(std::random_device{}()));
    Folder() { std::filesystem::create_directories(path); }
    Folder(const Folder&) = delete;
    Folder& operator=(const Folder&) = delete;
    ~Folder() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
};

/// A slide of one layer, two tiles across, each a few stored bytes: nothing here decodes a tile.
std::filesystem::path write_slide(const std::filesystem::path& folder)
{
    using namespace Iris::File::Serialization;
    const std::filesystem::path path = folder / "tiles.iris";
    const std::array<Iris::File::BYTE, 4> stream{0xFF, 0xD8, 0xFF, 0xD9};
    auto builder = Iris::File::Builder::create({.filepath = path});
    builder.set_tile_table({.encoding = Iris::TILE_ENCODING_JPEG, .format = Iris::FORMAT_R8G8B8A8,
                            .extent = {.width = ACROSS * LENGTH, .height = LENGTH, .layers = {{.xTiles = ACROSS, .yTiles = 1}}},
                            .planes = {1}, .tileLength = LENGTH});
    for (std::uint32_t tile = 0; tile < ACROSS; ++tile) builder.append_tile(0, tile, stream.data(), stream.size(), 0);
    const Iris::File::Offset offsets_at = builder->append(TileOffsetsCreateInfo{.entries = builder.tile_offsets()});
    const Iris::File::Offset extents_at = builder->append(LayerExtentsCreateInfo{
        .entries = {{.X_TILES = ACROSS, .Y_TILES = 1, .SCALE = 1.F, .Z_PLANES = 1}}});
    const Iris::File::Offset table = builder->append(TileTableCreateInfo{
        .ENCODING = Iris::File::constants::TileEncodings::TILE_ENCODING_JPEG,
        .FORMAT = Iris::File::constants::PixelFormats::FORMAT_R8G8B8A8,
        .TILE_OFFSETS_OFFSET = offsets_at, .LAYER_EXTENTS_OFFSET = extents_at,
        .X_EXTENT = ACROSS * LENGTH, .Y_EXTENT = LENGTH, .TILE_LENGTH = LENGTH});
    builder.finalize({.tileTable = table, .metadata = builder->append(MetadataCreateInfo{})});
    return path;
}

/// A little-endian writer for the `.bin` sidecar.
struct Bytes {
    std::vector<std::byte> data;
    template <class T> void put(T value)
    {
        auto raw = std::bit_cast<std::array<std::byte, sizeof(T)>>(value);
        if constexpr (std::endian::native == std::endian::big) std::reverse(raw.begin(), raw.end());
        data.insert(data.end(), raw.begin(), raw.end());
    }
    template <class T> void set(std::size_t at, T value)
    {
        const auto raw = std::bit_cast<std::array<std::byte, sizeof(T)>>(value);
        std::memcpy(data.data() + at, raw.data(), raw.size());
    }
};

/// Where the header fields and the tables lie.
constexpr std::size_t VERSION_AT = 4, VALUES_AT = 12, TILES_AT = 20, CODEBOOK_AT = 28;
constexpr std::size_t OFFSETS_AT = CODEBOOK_AT + std::size_t{ENTRIES} * VALUES;
constexpr std::size_t INDICES_AT = OFFSETS_AT + std::size_t{ACROSS} * 8;

/// The index of cell @p cell of tile 0; tile 1 has none.
std::uint16_t index_of(std::uint32_t cell) { return std::uint16_t(cell % ENTRIES); }
/// Entry @p entry's value @p value; entry 0 is all zero.
std::int8_t value_of(std::uint32_t entry, std::uint32_t value) { return entry == 0 ? 0 : std::int8_t(int(entry * 10 + value % 5) - 12); }

Bytes index_sidecar()
{
    Bytes bytes;
    for (const char c : {'I', 'R', 'V', 'Q'}) bytes.data.push_back(std::byte(c));
    bytes.put<std::uint16_t>(2);         // VERSION
    bytes.put<std::uint16_t>(0);         // LAYER
    bytes.put<std::uint32_t>(ENTRIES);
    bytes.put<std::uint16_t>(VALUES);
    bytes.put<std::uint16_t>(1);         // DTYPE: int8
    bytes.put<float>(SCALE);
    bytes.put<std::uint32_t>(ACROSS);    // TILES
    bytes.put<std::uint32_t>(CELLS);
    for (std::uint32_t entry = 0; entry < ENTRIES; ++entry)
        for (std::uint32_t value = 0; value < VALUES; ++value) bytes.put<std::int8_t>(value_of(entry, value));
    bytes.put<std::uint64_t>(INDICES_AT);
    bytes.put<std::uint64_t>(0);
    for (std::uint32_t cell = 0; cell < CELLS; ++cell) bytes.put<std::uint16_t>(index_of(cell));
    return bytes;
}

const std::vector<std::byte> MODEL{std::byte{0x08}, std::byte{0x09}, std::byte{0x12}, std::byte{0x00}};

void write_file(const std::filesystem::path& path, std::span<const std::byte> bytes)
{
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
    REQUIRE(file.good());
}

std::filesystem::path with_extension(std::filesystem::path path, const char* extension) { return path.replace_extension(extension); }

IrisSlide::Slide open(const std::filesystem::path& path)
{
    IrisSlide::Slide slide = IrisSlide::open_slide({.filePath = path.string()});
    REQUIRE(slide);
    return slide;
}

std::span<const std::byte> bytes_of(const Iris::Buffer& buffer)
{
    REQUIRE(buffer);
    return {static_cast<const std::byte*>(buffer->data()), buffer->size()};
}

} // namespace

TEST_CASE("A slide's model, codebook and tiles' VQ indices are read through the cipher calls", "[Api_08]")
{
    Folder folder;
    const auto path = write_slide(folder.path);
    write_file(with_extension(path, ".onnx"), MODEL);
    write_file(with_extension(path, ".bin"), index_sidecar().data);
    const auto slide = open(path);

    IrisSlide::CipherGetInfo info;
    const Iris::Result got = IrisSlide::get_cipher({.slide = slide, .layer = 0}, info);
    INFO(got.message);
    REQUIRE(got.succeeded());
    CHECK(info.layers == IrisSlide::Cipher::Layers{.start = 0, .number = 1});
    CHECK(info.model.contract == ModelContracts::MODEL_CONTRACT_RGB_CORRECTIONS);
    CHECK(std::ranges::equal(bytes_of(info.model.serialized), MODEL));
    CHECK(info.codebook.entries == ENTRIES);
    CHECK(info.codebook.values == VALUES);
    CHECK(info.codebook.role == CodebookRoles::CODEBOOK_ROLE_ADDED_AFTER_MODEL);
    CHECK(info.codebook.dtype == CodebookDtypes::CODEBOOK_INT8);
    CHECK(info.codebook.scale == SCALE);
    const auto codebook = bytes_of(info.codebook.stored);
    REQUIRE(codebook.size() == std::size_t{ENTRIES} * VALUES);
    CHECK(std::int8_t(codebook[2 * VALUES + 3]) == value_of(2, 3));
    CHECK(info.tile_streams == CipherStreams::CIPHER_STREAM_VQ_INDICES);

    std::vector<std::uint16_t> indices(CELLS, 9);
    IrisSlide::TileIndicesInfo read;
    REQUIRE(IrisSlide::read_tile_indices({.slide = slide, .layer = 0, .tile = 0}, indices, read).succeeded());
    CHECK(read.cells == CELLS);
    CHECK(read.stored);
    CHECK(indices[0] == index_of(0));
    CHECK(indices[CELLS - 1] == index_of(CELLS - 1));
    REQUIRE(IrisSlide::read_tile_indices({.slide = slide, .layer = 0, .tile = 1}, indices, read).succeeded());
    CHECK_FALSE(read.stored);
    CHECK(std::ranges::all_of(indices, [](std::uint16_t index) { return index == 0; }));
}

TEST_CASE("A slide with no cipher is a value: every field empty, and every tile's indices zero", "[Api_08]")
{
    Folder folder;
    const auto slide = open(write_slide(folder.path));
    IrisSlide::CipherGetInfo info;
    REQUIRE(IrisSlide::get_cipher({.slide = slide, .layer = 0}, info).succeeded());
    CHECK(info.layers.number == 0);
    CHECK(info.model.contract == ModelContracts::MODEL_CONTRACT_UNDEFINED);
    CHECK_FALSE(info.model.serialized);
    CHECK(info.codebook.role == CodebookRoles::CODEBOOK_ROLE_UNDEFINED);
    CHECK(info.codebook.entries == 0);
    CHECK_FALSE(info.codebook.stored);
    CHECK(info.tile_streams == CipherStreams::CIPHER_STREAM_UNDEFINED);
    std::vector<std::uint16_t> indices(CELLS, 9);
    IrisSlide::TileIndicesInfo read;
    REQUIRE(IrisSlide::read_tile_indices({.slide = slide, .layer = 0, .tile = 0}, indices, read).succeeded());
    CHECK_FALSE(read.stored);
    CHECK(read.cells == CELLS);
    CHECK(std::ranges::all_of(indices, [](std::uint16_t index) { return index == 0; }));
}

TEST_CASE("A slide with a model and no codebook hands back the model alone", "[Api_08]")
{
    Folder folder;
    const auto path = write_slide(folder.path);
    write_file(with_extension(path, ".onnx"), MODEL);
    const auto slide = open(path);
    IrisSlide::CipherGetInfo info;
    REQUIRE(IrisSlide::get_cipher({.slide = slide, .layer = 0}, info).succeeded());
    CHECK(info.layers == IrisSlide::Cipher::Layers{.start = 0, .number = 1});
    CHECK(info.model.contract == ModelContracts::MODEL_CONTRACT_RGB_CORRECTIONS);
    CHECK(std::ranges::equal(bytes_of(info.model.serialized), MODEL));
    CHECK(info.codebook.entries == 0);
    CHECK(info.tile_streams == CipherStreams::CIPHER_STREAM_UNDEFINED);
}

TEST_CASE("A malformed index file leaves the slide open and is refused by the cipher calls, naming the field", "[Api_08]")
{
    Folder folder;
    const auto path = write_slide(folder.path);
    write_file(with_extension(path, ".onnx"), MODEL);
    const auto refused = [&](Bytes bytes, const std::string& names) {
        write_file(with_extension(path, ".bin"), bytes.data);
        const auto slide = open(path);   // the tiles still read, as decoded
        IrisSlide::CipherGetInfo info;
        const Iris::Result got = IrisSlide::get_cipher({.slide = slide, .layer = 0}, info);
        CHECK(got.failed());
        CHECK_THAT(got.message, ContainsSubstring(names));
        std::vector<std::uint16_t> indices(CELLS);
        IrisSlide::TileIndicesInfo read;
        CHECK(IrisSlide::read_tile_indices({.slide = slide, .layer = 0, .tile = 0}, indices, read).failed());
    };
    Bytes bytes = index_sidecar();
    bytes.set<std::uint16_t>(VERSION_AT, 1);
    refused(bytes, "version 1");
    bytes = index_sidecar();
    bytes.set<std::uint16_t>(VALUES_AT, 47);
    refused(bytes, "47 values");
    bytes = index_sidecar();
    bytes.set<std::uint32_t>(TILES_AT, 3);
    refused(bytes, "3 tiles");
    bytes = index_sidecar();
    bytes.set<std::int8_t>(CODEBOOK_AT + 1, 4);
    refused(bytes, "entry 0");
    bytes = index_sidecar();
    bytes.data.resize(INDICES_AT + 10);
    refused(bytes, "tile 0");
}

TEST_CASE("A tile's indices are refused into a span too short, naming both sizes, and past the codebook, naming the index", "[Api_08]")
{
    Folder folder;
    const auto path = write_slide(folder.path);
    Bytes bytes = index_sidecar();
    bytes.set<std::uint16_t>(INDICES_AT + 2 * 7, ENTRIES);
    write_file(with_extension(path, ".onnx"), MODEL);
    write_file(with_extension(path, ".bin"), bytes.data);
    const auto slide = open(path);
    IrisSlide::TileIndicesInfo read;
    std::vector<std::uint16_t> short_span(CELLS - 1);
    Iris::Result got = IrisSlide::read_tile_indices({.slide = slide, .layer = 0, .tile = 0}, short_span, read);
    CHECK(got.failed());
    CHECK_THAT(got.message, ContainsSubstring(std::to_string(CELLS)) && ContainsSubstring(std::to_string(CELLS - 1)));
    std::vector<std::uint16_t> indices(CELLS);
    got = IrisSlide::read_tile_indices({.slide = slide, .layer = 0, .tile = 0}, indices, read);
    CHECK(got.failed());
    CHECK_THAT(got.message, ContainsSubstring("index 3"));
}
