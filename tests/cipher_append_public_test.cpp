// Copyright (c) 2026 Aptix Bio
//
// RTM Api_09
// CipherAppendPublic_32.14: append_cipher, declared in Iris-Slide's public header
// IrisSlideCipherAppend.hpp, reached as a consumer reaches it: this executable is compiled with
// IrisSlideStatic's include directories alone (include/, Iris-Headers' and IFE's installed headers),
// with none of src/, as a parent build (ARCHITECTURE D31) or an installed package sees Iris-Slide.
// As a consumer's test would, it appends a cipher to a copy of a hosted decode golden (D27) and
// reads it back through get_cipher and read_tile_indices.
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <random>
#include <span>
#include <string>
#include <system_error>
#include <string_view>
#include <vector>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include "IrisCore.hpp"
#include "IrisSlideCipherAppend.hpp"
#include "IrisSlideCore.hpp"
#include "IrisSlideTiles.hpp"
#include "encoder_test_support.hpp"

using Catch::Matchers::ContainsSubstring;
using Iris::File::constants::CodebookDtypes;
using Iris::File::constants::CodebookRoles;
using Iris::File::constants::ModelContracts;

namespace {
constexpr std::uint32_t TOP_LAYER = 3;                   // the 8 x 8-tile golden at layer step 2 has four layers
constexpr std::uint32_t TILES     = 64;
constexpr std::uint32_t CELLS     = (256 / 4) * (256 / 4);
constexpr std::uint32_t ENTRIES   = 2;
constexpr std::uint16_t VALUES    = 48;
constexpr std::uint32_t INDEXED   = 5;                   // the one tile given indices; the rest are omitted
constexpr std::int8_t   ENTRY_1   = -3;
/// A model's bytes as a slide stores them, opaque to the cipher's reader: not ONNX, so ONNX Runtime refuses them.
const std::vector<std::uint8_t> MODEL = [] {
    constexpr std::string_view TEXT = "an opaque model ONNX Runtime refuses";
    return std::vector<std::uint8_t>(TEXT.begin(), TEXT.end());
}();

/// The test's model, MODEL's bytes under MODEL_CONTRACT_RGB_CORRECTIONS, viewed in place.
IrisSlide::Cipher::OnnxModel model_desc ()
{
    return {.contract = ModelContracts::MODEL_CONTRACT_RGB_CORRECTIONS,
            .serialized = Iris::Wrap_weak_buffer_fom_data(MODEL.data(), MODEL.size())};
}
} // namespace

TEST_CASE("append_cipher is reached through Iris-Slide's public headers alone", "[Api_09]")
{
    const encoder_test::ScratchFolder folder("public");
    const auto path = folder.path / "grid_8x8.jpeg.iris";
    std::filesystem::copy_file(std::filesystem::path(IRIS_SLIDE_GOLDENS) / "iris" / "grid_8x8.jpeg.iris", path);
    std::vector<std::int8_t> codebook(std::size_t{ENTRIES} * VALUES, 0);
    std::fill(codebook.begin() + VALUES, codebook.end(), ENTRY_1);
    std::vector<std::uint16_t> indices(CELLS);
    for (std::uint32_t cell = 0; cell < CELLS; ++cell) indices[cell] = std::uint16_t(cell % ENTRIES);
    std::vector<std::span<const std::uint16_t>> tiles(TILES);
    tiles[INDEXED] = indices;

    IrisSlide::CipherAppendInfo info;
    const Iris::Result appended = IrisSlide::append_cipher(
        {.slide = path,
         .layers = {.start = TOP_LAYER, .number = 1},
         .model = model_desc(),
         .codebook = {.role = CodebookRoles::CODEBOOK_ROLE_ADDED_AFTER_MODEL, .entries = ENTRIES, .values = VALUES,
                      .dtype = CodebookDtypes::CODEBOOK_INT8, .multiplier = 1.F,
                      .stored = Iris::Wrap_weak_buffer_fom_data(codebook.data(), codebook.size())},
         .tile_indices = tiles,
         .lanes = IrisSlide::CIPHER_LANES_DEFAULT},
        info);
    INFO(appended.message);
    REQUIRE(appended.succeeded());
    CHECK(info.stored_tiles == 1);
    CHECK(std::filesystem::file_size(path) == info.at + info.total);

    const IrisSlide::Slide slide = IrisSlide::open_slide({.filePath = path.string()});
    REQUIRE(slide);
    IrisSlide::CipherGetInfo cipher;
    REQUIRE(IrisSlide::get_cipher({.slide = slide, .layer = TOP_LAYER}, cipher).succeeded());
    CHECK(cipher.layers == IrisSlide::Cipher::Layers {.start = TOP_LAYER, .number = 1});
    CHECK(cipher.model.contract == ModelContracts::MODEL_CONTRACT_RGB_CORRECTIONS);
    CHECK(cipher.codebook.entries == ENTRIES);
    std::vector<std::uint16_t> read(CELLS, 9);
    IrisSlide::TileIndicesInfo read_info;
    REQUIRE(IrisSlide::read_tile_indices({.slide = slide, .layer = TOP_LAYER, .tile = INDEXED}, read, read_info).succeeded());
    CHECK(read_info.stored);
    CHECK(read == indices);
}

TEST_CASE("A slide the Iris File Extension cannot read is refused with IFE's own domain", "[Api_09]")
{
    // ARCHITECTURE D12: IFE's failure reaches the caller as IFE returned it, so its exact code is
    // kept, where a SlideError would replace it.
    const encoder_test::ScratchFolder folder("public");
    IrisSlide::CipherAppendInfo info {.at = 7};
    const Iris::Result refused = IrisSlide::append_cipher(
        {.slide = folder.path / "absent.iris", .layers = {.start = 0, .number = 1}, .model = model_desc()}, info);
    CHECK(refused.failed());
    CHECK(refused.domain == Iris::Domain::IRIS_FILE_EXTENSION);
    CHECK(info.at == 7);
}
