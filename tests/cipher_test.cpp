// Copyright (c) 2026 Aptix Bio
//
// RTM Api_08, Encode_18
// SlideCipher_36.8 and CipherStreamWriter_32.8: a slide's codec cipher appended to it in place, and
// read back through get_cipher and read_tile_indices, the calls an engine reads a slide's ONNX model,
// VQ codebook and tiles' VQ indices through. The slide is written through IFE's Builder in the test,
// one layer of two tiles at a tile length of 128 (32 x 32 cells); its cipher is appended by
// append_cipher, each tile's indices coded by Iris-Slide's rANS coder and framed by IFE.
#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <span>
#include <string>
#include <type_traits>
#include <string_view>
#include <vector>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include "IFE_Builder.hpp"
#include "IFE_Bytes.hpp"
#include "IrisBuffer.hpp"
#include "IrisCore.hpp"
#include "IrisMemory.hpp"
#include "IrisSlideCipher.hpp"
#include "IrisSlideCipherAppend.hpp"
#include "IrisSlideIndexFile.hpp"
#include "IrisSlideCipherRollback.hpp"
#include "IrisSlideCore.hpp"
#include "IrisSlideTiles.hpp"
#include "encoder_test_support.hpp"

using Catch::Matchers::ContainsSubstring;
using Iris::File::constants::CipherStreams;
using Iris::File::constants::CodebookDtypes;
using Iris::File::constants::CodebookRoles;
using Iris::File::constants::ModelContracts;
using encoder_test::fnv1a;

namespace {

constexpr std::uint16_t LENGTH = 128;
constexpr std::uint32_t ACROSS = 2;
constexpr std::uint32_t CELLS = (LENGTH / 4) * (LENGTH / 4);
constexpr std::uint32_t ENTRIES = 3;
constexpr std::uint16_t VALUES = 48;
constexpr float MULTIPLIER = 0.5F;

/// Each tile's stored stream: an empty JPEG, its start and end markers alone.
constexpr std::array<Iris::File::BYTE, 4> TILE_STREAM {0xFF, 0xD8, 0xFF, 0xD9};

/// A slide of one layer, two tiles across, each a few stored bytes: nothing here decodes a tile.
std::filesystem::path write_slide(const std::filesystem::path& folder)
{
    using namespace Iris::File::Serialization;
    const std::filesystem::path path = folder / "tiles.iris";
    const auto& stream = TILE_STREAM;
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

/// The index of cell @p cell of tile 0; tile 1 has none.
std::uint16_t index_of(std::uint32_t cell) { return std::uint16_t(cell % ENTRIES); }
/// Entry @p entry's value @p value; entry 0 is all zero.
std::int8_t value_of(std::uint32_t entry, std::uint32_t value) { return entry == 0 ? 0 : std::int8_t(int(entry * 10 + value % 5) - 12); }

/// A model's bytes as a slide stores them, opaque to the cipher's reader: not ONNX, so ONNX Runtime refuses them.
const std::vector<std::uint8_t> MODEL = [] {
    constexpr std::string_view TEXT = "an opaque model ONNX Runtime refuses";
    return std::vector<std::uint8_t>(TEXT.begin(), TEXT.end());
}();

std::vector<std::uint8_t> codebook_bytes()
{
    std::vector<std::uint8_t> bytes;
    for (std::uint32_t entry = 0; entry < ENTRIES; ++entry)
        for (std::uint32_t value = 0; value < VALUES; ++value) bytes.push_back(std::bit_cast<std::uint8_t>(value_of(entry, value)));
    return bytes;
}

std::vector<std::uint16_t> tile0_indices()
{
    std::vector<std::uint16_t> indices(CELLS);
    for (std::uint32_t cell = 0; cell < CELLS; ++cell) indices[cell] = index_of(cell);
    return indices;
}

/// What the tests append: the model, the int8 codebook, tile 0's indices and tile 1 omitted.
struct Cipher {
    std::vector<std::uint8_t> codebook = codebook_bytes();
    std::vector<std::uint16_t> tile0 = tile0_indices();
    std::vector<std::span<const std::uint16_t>> tiles {tile0, {}};

    Cipher() = default;
    Cipher(const Cipher&) = delete;
    Cipher& operator=(const Cipher&) = delete;

    IrisSlide::CipherAppendDesc desc(const std::filesystem::path& slide) const
    {
        return {.slide = slide,
                .layers = {.start = 0, .number = 1},
                .model = {.contract = ModelContracts::MODEL_CONTRACT_RGB_CORRECTIONS,
                          .serialized = Iris::Wrap_weak_buffer_fom_data(MODEL.data(), MODEL.size())},
                .codebook = {.role = CodebookRoles::CODEBOOK_ROLE_ADDED_AFTER_MODEL, .entries = ENTRIES, .values = VALUES,
                             .dtype = CodebookDtypes::CODEBOOK_INT8, .multiplier = MULTIPLIER,
                             .stored = Iris::Wrap_weak_buffer_fom_data(codebook.data(), codebook.size())},
                .tile_indices = tiles};
    }
};

/// @p desc appended, which has to succeed; where it went.
IrisSlide::CipherAppendInfo appended_to(const IrisSlide::CipherAppendDesc& desc)
{
    IrisSlide::CipherAppendInfo info;
    const Iris::Result appended = IrisSlide::append_cipher(desc, info);
    INFO(appended.message);
    REQUIRE(appended.succeeded());
    return info;
}

std::vector<std::uint8_t> file_bytes(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

IrisSlide::Slide open(const std::filesystem::path& path)
{
    IrisSlide::Slide slide = IrisSlide::open_slide({.filePath = path.string()});
    REQUIRE(slide);
    return slide;
}

std::span<const std::uint8_t> bytes_of(const Iris::Buffer& buffer)
{
    REQUIRE(buffer);
    return {static_cast<const std::uint8_t*>(buffer->data()), buffer->size()};
}

/// A little-endian writer for the version-2 index file, through IFE's store, as the reader loads it;
/// a signed integer is stored as its unsigned type's bytes.
struct Bytes {
    std::vector<std::uint8_t> data;
    template <class T>
        requires std::is_arithmetic_v<T>
    void put(T value)
    {
        data.resize(data.size() + sizeof(T));
        set(data.size() - sizeof(T), value);
    }
    template <class T>
        requires std::is_arithmetic_v<T>
    void set(std::size_t at, T value)
    {
        if constexpr (std::is_integral_v<T> && std::is_signed_v<T>)
            Iris::File::store(data.data() + at, static_cast<std::make_unsigned_t<T>>(value));
        else
            Iris::File::store(data.data() + at, value);
    }
};

/// Where the index file's header fields and tables lie.
constexpr std::size_t VERSION_AT = 4, VALUES_AT = 12, TILES_AT = 20, CODEBOOK_AT = 28;
constexpr std::size_t OFFSETS_AT = CODEBOOK_AT + std::size_t{ENTRIES} * VALUES;
constexpr std::size_t INDICES_AT = OFFSETS_AT + std::size_t{ACROSS} * 8;

Bytes index_file()
{
    Bytes bytes;
    for (const char c : {'I', 'R', 'V', 'Q'}) bytes.data.push_back(std::uint8_t(c));
    bytes.put<std::uint16_t>(2);         // VERSION
    bytes.put<std::uint16_t>(0);         // LAYER
    bytes.put<std::uint32_t>(ENTRIES);
    bytes.put<std::uint16_t>(VALUES);
    bytes.put<std::uint16_t>(1);         // DTYPE: int8
    bytes.put<float>(MULTIPLIER);
    bytes.put<std::uint32_t>(ACROSS);    // TILES
    bytes.put<std::uint32_t>(CELLS);
    for (std::uint32_t entry = 0; entry < ENTRIES; ++entry)
        for (std::uint32_t value = 0; value < VALUES; ++value) bytes.put<std::int8_t>(value_of(entry, value));
    bytes.put<std::uint64_t>(INDICES_AT);
    bytes.put<std::uint64_t>(0);
    for (std::uint32_t cell = 0; cell < CELLS; ++cell) bytes.put<std::uint16_t>(index_of(cell));
    return bytes;
}

void write_file(const std::filesystem::path& path, std::span<const std::uint8_t> bytes)
{
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
    REQUIRE(file.good());
}

} // namespace

TEST_CASE("A cipher appended in place reads back through get_cipher and read_tile_indices", "[Api_08][Encode_18]")
{
    const encoder_test::ScratchFolder folder("cipher");
    const auto path = write_slide(folder.path);
    const auto before = file_bytes(path);
    const Cipher cipher;
    const IrisSlide::CipherAppendInfo appended = appended_to(cipher.desc(path));
    CHECK(appended.at == before.size());
    CHECK(appended.stored_tiles == 1);
    CHECK(appended.precision == 12);
    CHECK(file_bytes(path).size() == appended.at + appended.total);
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
    CHECK(info.codebook.multiplier == MULTIPLIER);
    CHECK(std::ranges::equal(bytes_of(info.codebook.stored), cipher.codebook));
    CHECK(info.tile_streams == CipherStreams::CIPHER_STREAM_VQ_INDICES);

    std::vector<std::uint16_t> indices(CELLS, 9);
    IrisSlide::TileIndicesInfo read;
    REQUIRE(IrisSlide::read_tile_indices({.slide = slide, .layer = 0, .tile = 0}, indices, read).succeeded());
    CHECK(read.cells == CELLS);
    CHECK(read.stored);
    CHECK(std::ranges::equal(indices, cipher.tile0));
    REQUIRE(IrisSlide::read_tile_indices({.slide = slide, .layer = 0, .tile = 1}, indices, read).succeeded());
    CHECK_FALSE(read.stored);
    CHECK(std::ranges::all_of(indices, [](std::uint16_t index) { return index == 0; }));
}

TEST_CASE("A slide whose cipher cannot be read opens, refuses its cipher with IFE's failure, and hands out its tiles", "[Api_08]")
{
    const encoder_test::ScratchFolder folder("cipher");
    const auto path = write_slide(folder.path);
    const Cipher cipher;
    const IrisSlide::CipherAppendInfo appended = appended_to(cipher.desc(path));
    {   // The first entry's model slot names CIPHER itself, the run's first block: a block of another
        // kind, which IFE's reader refuses
        using CipherBlock = Iris::File::blocks::CIPHER;
        Iris::Memory memory;
        REQUIRE(Iris::create_memory({.capacity = std::filesystem::file_size(path), .filepath = path}, memory).succeeded());
        Iris::File::store<std::uint64_t>(memory.base() + appended.at + CipherBlock::header_size +
                                         CipherBlock::CIPHER_ENTRY::offset::ONNX_MODEL_OFFSET, appended.at);
        memory.close();
    }
    const auto slide = open(path);

    IrisSlide::CipherGetInfo info;
    const Iris::Result got = IrisSlide::get_cipher({.slide = slide, .layer = 0}, info);
    CHECK(got.failed());
    CHECK(got.domain == Iris::Domain::IRIS_FILE_EXTENSION);   // IFE's failure as IFE returned it (D12)
    std::vector<std::uint16_t> indices(CELLS, 9);
    IrisSlide::TileIndicesInfo read;
    const Iris::Result indexed = IrisSlide::read_tile_indices({.slide = slide, .layer = 0, .tile = 0}, indices, read);
    CHECK(indexed.failed());
    CHECK(indexed.message == got.message);   // the one refusal the open recorded
    CHECK(std::ranges::all_of(indices, [](std::uint16_t index) { return index == 9; }));   // written only on success

    IrisSlide::TileGetInfo tile;
    const Iris::Result stored = IrisSlide::get_tile({.slide = slide, .layer = 0, .tile = 0}, tile);
    INFO(stored.message);
    CHECK(stored.succeeded());
    CHECK(tile.bytes == TILE_STREAM.size());
}

TEST_CASE("An fp16 codebook with a multiplier other than 1 is refused by IFE's Builder, its failure as IFE returned it, the slide as it was",
          "[Encode_18]")
{
    // The specification's rule of MULTIPLIER against DTYPE is IFE's to check; Iris-Slide passes its refusal
    // on as IFE returned it (ARCHITECTURE D12), and the append leaves the slide as it found it.
    const encoder_test::ScratchFolder folder("cipher");
    const auto path = write_slide(folder.path);
    const auto before = file_bytes(path);
    const Cipher cipher;
    IrisSlide::CipherAppendDesc desc = cipher.desc(path);
    const std::vector<std::uint8_t> halves(std::size_t{ENTRIES} * VALUES * sizeof(std::uint16_t), 0);   // every entry zero, entry 0 among them
    constexpr float NOT_ONE = 2.F;
    desc.codebook.dtype = CodebookDtypes::CODEBOOK_FP16;
    desc.codebook.multiplier = NOT_ONE;
    desc.codebook.stored = Iris::Wrap_weak_buffer_fom_data(halves.data(), halves.size());
    IrisSlide::CipherAppendInfo info {.at = 7};
    const Iris::Result refused = IrisSlide::append_cipher(desc, info);
    INFO(refused.message);
    CHECK(refused.domain == Iris::Domain::IRIS_FILE_EXTENSION);
    CHECK(refused.code_as<Iris::File::FileError>() == Iris::File::FileError::CONFORMANCE);
    CHECK_THAT(refused.message, ContainsSubstring("MULTIPLIER"));
    CHECK(info.at == 7);   // written only on success
    CHECK(file_bytes(path) == before);
}

TEST_CASE("The appended run is the same bytes on every platform", "[Encode_18]")
{
    // The table from the counts, the rANS coder and IFE's framing are integer arithmetic alone, so a
    // Windows, Linux or wasm32 build writes the bytes a macOS build does, and reads them the same way.
    // The length and hash were taken from the first macOS arm64 run (Apple clang 21, 2026-12-02), and
    // taken again for IFE's flattened CIPHER (Aptix-Bio/Iris-File-Extension#21: no header block before
    // the entries, 18 bytes fewer) from a Windows x64 clang-cl run (2026-12-03). The hash was taken
    // again for IFE's file summary after the header (Aptix-Bio/Iris-File-Extension#23), which moves
    // every block and so the offsets the run records, its length unchanged, from the Linux x64 (GCC
    // and Clang) and arm64 runs at b8df69f, which agree (2026-12-07); every other cell has to reproduce
    // them. Both were taken again on macOS arm64 (2026-12-11) when the test's model became opaque text
    // bytes ONNX Runtime refuses, 32 bytes longer than the four it replaced.
    const encoder_test::ScratchFolder folder("cipher");
    const auto path = write_slide(folder.path);
    const Cipher cipher;
    const IrisSlide::CipherAppendInfo appended = appended_to(cipher.desc(path));
    const auto after = file_bytes(path);
    const std::uint64_t hash = fnv1a(std::span(after).subspan(static_cast<std::size_t>(appended.at)));
    INFO("FNV-1a of the run and its streams: 0x" << std::hex << hash);
    CHECK(appended.total == 568U);
    CHECK(hash == 0x27D9B65F5FD47F84ULL);
}

TEST_CASE("A slide with no cipher is a value: every field empty, and every tile's indices zero", "[Api_08]")
{
    const encoder_test::ScratchFolder folder("cipher");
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

TEST_CASE("A model ONNX Runtime refuses leaves its tiles read as decoded, and get_cipher says why", "[Api_04][Api_08]")
{
    // MODEL is no ONNX model: the slide carries it, ONNX Runtime cannot load it.
    const encoder_test::ScratchFolder folder("cipher");
    const auto path = write_slide(folder.path);
    const Cipher cipher;
    appended_to(cipher.desc(path));
    const auto slide = open(path);
    IrisSlide::TileReadInfo read;
    REQUIRE(IrisSlide::get_tile_read_info({.slide = slide, .layer = 0, .tile = 0}, read).succeeded());
    CHECK(read.correction == IrisSlide::TileCorrection::DECODED);
    IrisSlide::CipherGetInfo info;
    REQUIRE(IrisSlide::get_cipher({.slide = slide, .layer = 0}, info).succeeded());
    CHECK(std::ranges::equal(bytes_of(info.model.serialized), MODEL));   // the model is still handed out as stored
#if IRIS_SLIDE_ONNX_RUNTIME
    INFO(info.model_refusal);
    CHECK_FALSE(info.model_refusal.empty());
#else
    CHECK(info.model_refusal.empty());   // nothing tried to load it
#endif
}

TEST_CASE("An INT8 codebook's entries are applied times its multiplier, as the same values stored as FP16", "[Api_04][Api_08]")
{
    // The test codebook's INT8 values at MULTIPLIER, and the same values in 8-bit units as binary16,
    // which halves of small integers are exactly.
    const std::vector<std::uint8_t> int8 = codebook_bytes();
    std::vector<std::uint8_t> fp16(std::size_t{ENTRIES} * VALUES * sizeof(std::uint16_t));
    for (std::uint32_t entry = 0; entry < ENTRIES; ++entry)
        for (std::uint32_t value = 0; value < VALUES; ++value)
            Iris::File::store<std::uint16_t>(fp16.data() + (std::size_t{entry} * VALUES + value) * sizeof(std::uint16_t),
                                             Iris::File::float_to_half(float(value_of(entry, value)) * MULTIPLIER));
    using View = Iris::File::CipherEntryView::Codebook;
    const View as_int8 {.k = ENTRIES, .d = VALUES, .role = CodebookRoles::CODEBOOK_ROLE_ADDED_AFTER_MODEL,
                        .dtype = CodebookDtypes::CODEBOOK_INT8, .multiplier = MULTIPLIER, .values = int8};
    const View as_fp16 {.k = ENTRIES, .d = VALUES, .role = CodebookRoles::CODEBOOK_ROLE_ADDED_AFTER_MODEL,
                        .dtype = CodebookDtypes::CODEBOOK_FP16, .multiplier = 1.F, .values = fp16};
    for (std::uint16_t entry = 0; entry < ENTRIES; ++entry)
        for (std::size_t value = 0; value < VALUES; ++value) {
            INFO("entry " << entry << ", value " << value);
            CHECK(IrisSlide::codebook_value(as_int8, entry, value) == double(value_of(entry, std::uint32_t(value))) * MULTIPLIER);
            CHECK(IrisSlide::codebook_value(as_int8, entry, value) == IrisSlide::codebook_value(as_fp16, entry, value));
        }
}

TEST_CASE("A model appended alone is handed back alone", "[Api_08][Encode_18]")
{
    const encoder_test::ScratchFolder folder("cipher");
    const auto path = write_slide(folder.path);
    const Cipher cipher;
    IrisSlide::CipherAppendDesc desc = cipher.desc(path);
    desc.codebook = {};
    desc.tile_indices = {};
    const IrisSlide::CipherAppendInfo appended = appended_to(desc);
    CHECK(appended.run_size == appended.total);
    const auto slide = open(path);
    IrisSlide::CipherGetInfo info;
    REQUIRE(IrisSlide::get_cipher({.slide = slide, .layer = 0}, info).succeeded());
    CHECK(info.layers == IrisSlide::Cipher::Layers{.start = 0, .number = 1});
    CHECK(info.model.contract == ModelContracts::MODEL_CONTRACT_RGB_CORRECTIONS);
    CHECK(std::ranges::equal(bytes_of(info.model.serialized), MODEL));
    CHECK(info.codebook.entries == 0);
    CHECK(info.tile_streams == CipherStreams::CIPHER_STREAM_UNDEFINED);
    std::vector<std::uint16_t> indices(CELLS, 9);
    IrisSlide::TileIndicesInfo read;
    REQUIRE(IrisSlide::read_tile_indices({.slide = slide, .layer = 0, .tile = 0}, indices, read).succeeded());
    CHECK_FALSE(read.stored);
}

TEST_CASE("An append is refused before anything is written, naming the field, and leaves the slide as it was", "[Encode_18]")
{
    const encoder_test::ScratchFolder folder("cipher");
    const auto path = write_slide(folder.path);
    const auto before = file_bytes(path);
    IrisSlide::CipherAppendInfo untouched {.at = 7};
    const auto refused = [&path, &before, &untouched](const IrisSlide::CipherAppendDesc& desc, const std::string& names) {
        const Iris::Result got = IrisSlide::append_cipher(desc, untouched);
        CHECK(got.failed());
        CHECK_THAT(got.message, ContainsSubstring(names));
        CHECK(untouched.at == 7);
        CHECK(file_bytes(path) == before);
    };
    {
        Cipher cipher;
        cipher.tile0[7] = ENTRIES;
        refused(cipher.desc(path), "holds index 3");
    }
    {
        Cipher cipher;
        cipher.tiles.pop_back();
        refused(cipher.desc(path), "indices for 1 tiles");
    }
    {
        Cipher cipher;
        cipher.tile0.pop_back();
        cipher.tiles = {cipher.tile0, {}};
        refused(cipher.desc(path), std::to_string(CELLS - 1) + " indices");
    }
    {
        Cipher cipher;
        cipher.codebook[1] = 4;
        refused(cipher.desc(path), "entry 0");
    }
    const Cipher cipher;
    IrisSlide::CipherAppendDesc desc = cipher.desc(path);
    desc.model.serialized = nullptr;
    refused(desc, "no model");
    desc = cipher.desc(path);
    desc.layers = {.start = 1, .number = 1};
    refused(desc, "layers 1 to 1");

    (void)appended_to(cipher.desc(path));
    const auto appended = file_bytes(path);
    const Iris::Result again = IrisSlide::append_cipher(cipher.desc(path), untouched);
    CHECK(again.failed());
    CHECK_THAT(again.message, ContainsSubstring("already carries a cipher"));
    CHECK(file_bytes(path) == appended);
}

TEST_CASE("A failed append's rollback that cannot reach the slide says so, naming the path and the step", "[Encode_18]")
{
    // put_back reports a slide it cannot open for writing, which an append then names beside its own
    // failure: a path with no file, and a folder where the slide was. A folder refuses every user,
    // since a slide made read-only is still written by a root process, as a CI container may run.
    const encoder_test::ScratchFolder folder("cipher");
    const IrisSlide::SlideFields fields {.file_size = 64, .tile_table = 16};
    const std::filesystem::path absent = folder.path / "absent.iris";
    const std::string missing = IrisSlide::put_back(absent, fields);
    CHECK_THAT(missing, ContainsSubstring(absent.string()));
    CHECK_THAT(missing, ContainsSubstring("could not be opened to put back its header"));
    CHECK_FALSE(std::filesystem::exists(absent));

    const std::filesystem::path in_place = folder.path / "folder.iris";
    REQUIRE(std::filesystem::create_directory(in_place));
    const std::string refused = IrisSlide::put_back(in_place, fields);
    CHECK_THAT(refused, ContainsSubstring(in_place.string()));
    CHECK_THAT(refused, ContainsSubstring("could not be opened to put back its header"));
    CHECK(std::filesystem::is_directory(in_place));
}

TEST_CASE("A tile's indices are refused into a span too short, naming both sizes", "[Api_08]")
{
    const encoder_test::ScratchFolder folder("cipher");
    const auto path = write_slide(folder.path);
    const Cipher cipher;
    (void)appended_to(cipher.desc(path));
    const auto slide = open(path);
    IrisSlide::TileIndicesInfo read;
    std::vector<std::uint16_t> short_span(CELLS - 1);
    const Iris::Result got = IrisSlide::read_tile_indices({.slide = slide, .layer = 0, .tile = 0}, short_span, read);
    CHECK(got.failed());
    CHECK_THAT(got.message, ContainsSubstring(std::to_string(CELLS)) && ContainsSubstring(std::to_string(CELLS - 1)));
}

TEST_CASE("A version-2 index file is read for its slide, and a malformed one refused naming the field", "[Encode_18]")
{
    const encoder_test::ScratchFolder folder("cipher");
    const auto path = write_slide(folder.path);
    const auto index_path = folder.path / "tiles.bin";
    Iris::File::Parser parser;
    REQUIRE(Iris::File::create_parser({.filepath = path}, parser).succeeded());
    const Iris::File::Abstraction::File* file = nullptr;
    REQUIRE(parser.abstraction(file).succeeded());

    write_file(index_path, index_file().data);
    const IrisSlide::IndexFile read = IrisSlide::read_index_file(index_path, *file);
    CHECK(read.layer == 0);
    CHECK(read.entries == ENTRIES);
    CHECK(read.values == VALUES);
    CHECK(read.dtype == CodebookDtypes::CODEBOOK_INT8);
    CHECK(read.multiplier == MULTIPLIER);
    CHECK(read.codebook == codebook_bytes());
    REQUIRE(read.tiles.size() == ACROSS);
    CHECK(read.tiles[0] == tile0_indices());
    CHECK(read.tiles[1].empty());

    const auto refused = [&index_path, &file](const Bytes& bytes, const std::string& names) {
        write_file(index_path, bytes.data);
        try {
            (void)IrisSlide::read_index_file(index_path, *file);
            FAIL("the index file was not refused: " << names);
        } catch (const std::invalid_argument& e) {
            CHECK_THAT(std::string(e.what()), ContainsSubstring(names));
        }
    };
    Bytes bytes = index_file();
    bytes.set<std::uint16_t>(VERSION_AT, 1);
    refused(bytes, "version 1");
    bytes = index_file();
    bytes.set<std::uint16_t>(VALUES_AT, 47);
    refused(bytes, "47 values");
    bytes = index_file();
    bytes.set<std::uint32_t>(TILES_AT, 3);
    refused(bytes, "3 tiles");
    bytes = index_file();
    bytes.set<std::int8_t>(CODEBOOK_AT + 1, 4);
    refused(bytes, "entry 0");
    bytes = index_file();
    bytes.data.resize(INDICES_AT + 10);
    refused(bytes, "tile 0");
    bytes = index_file();
    bytes.set<std::uint16_t>(INDICES_AT + 2 * 7, ENTRIES);
    refused(bytes, "index 3");
}
