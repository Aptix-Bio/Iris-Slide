// RTM Api_08
//
// The files beside a slide read field by field, each bound checked before the bytes it covers are
// read, so a short or hostile file is refused by name and never read past its end.
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include "IrisSlidePriv.hpp"
#include "IrisSlideCipher.hpp"

namespace IrisSlide {
namespace {
constexpr std::array<std::byte, 4> INDEX_MAGIC {std::byte{'I'}, std::byte{'R'}, std::byte{'V'}, std::byte{'Q'}};
constexpr std::uint16_t INDEX_VERSION = 2;
constexpr std::size_t INDEX_HEADER_BYTES = 28;   // MAGIC to CELLS
constexpr std::uint16_t CODEBOOK_VALUES = 48;    // RGB of a 4 x 4 cell, model contract 1
constexpr std::uint32_t CELL_SIDE = 4;

[[noreturn]] void refuse(const std::string& what)
{
    throw std::runtime_error("the index file's " + what);
}

/// The little-endian value of type T at @p at, inside @p bytes (checked by the caller).
template <class T> T load(std::span<const std::byte> bytes, std::size_t at) noexcept
{
    std::array<std::byte, sizeof(T)> raw {};
    std::memcpy(raw.data(), bytes.data() + at, raw.size());
    if constexpr (std::endian::native == std::endian::big) std::reverse(raw.begin(), raw.end());
    return std::bit_cast<T>(raw);
}

/// The bytes of the file at @p path, or none when there is no such file.
std::optional<std::vector<std::byte>> read_file(const std::filesystem::path& path)
{
    std::error_code missing;
    if (!std::filesystem::is_regular_file(path, missing)) return std::nullopt;
    std::ifstream file(path, std::ios::binary);
    std::vector<char> raw((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    if (file.bad()) throw std::runtime_error("the file " + path.string() + " could not be read");
    std::vector<std::byte> bytes(raw.size());
    std::memcpy(bytes.data(), raw.data(), raw.size());
    return bytes;
}

using Iris::File::constants::CodebookDtypes;

/// A stored value's width for @p dtype, refusing a type not listed.
std::size_t value_bytes(CodebookDtypes dtype)
{
    switch (dtype) {
        case CodebookDtypes::CODEBOOK_INT8: return 1;
        case CodebookDtypes::CODEBOOK_FP16: return 2;
        case CodebookDtypes::CODEBOOK_DTYPE_UNDEFINED: break;
    }
    refuse("codebook type " + std::to_string(unsigned(dtype)) + "; 1 (int8) or 2 (fp16)");
}

void read_indices(CipherFiles& files, std::vector<std::byte> bytes, const Iris::File::Abstraction::File& file)
{
    const std::span<const std::byte> all(bytes);
    if (all.size() < INDEX_HEADER_BYTES) refuse("header: a file of " + std::to_string(all.size()) + " bytes; " +
                                                std::to_string(INDEX_HEADER_BYTES) + " at least");
    if (!std::equal(INDEX_MAGIC.begin(), INDEX_MAGIC.end(), all.begin())) refuse("magic; IRVQ");
    if (const auto version = load<std::uint16_t>(all, 4); version != INDEX_VERSION)
        refuse("version " + std::to_string(version) + "; " + std::to_string(INDEX_VERSION));
    const std::uint32_t layer = load<std::uint16_t>(all, 6);
    const std::uint32_t entries = load<std::uint32_t>(all, 8);
    const std::uint16_t values = load<std::uint16_t>(all, 12);
    const auto dtype_stored = load<std::uint16_t>(all, 14);
    if (dtype_stored > 0xFFU) refuse("codebook type " + std::to_string(dtype_stored) + "; 1 (int8) or 2 (fp16)");
    const auto dtype = CodebookDtypes(dtype_stored);
    const float scale = load<float>(all, 16);
    const std::uint32_t tiles = load<std::uint32_t>(all, 20);
    const std::uint32_t cells = load<std::uint32_t>(all, 24);
    const std::size_t width = value_bytes(dtype);

    const auto& layers = file.tileTable.extent.layers;
    if (layer >= layers.size()) refuse("layer " + std::to_string(layer) + "; the slide has " + std::to_string(layers.size()));
    if (layer != files.layer) refuse("layer " + std::to_string(layer) + "; the model serves layer " + std::to_string(files.layer));
    const std::uint64_t layer_tiles = std::uint64_t{layers[layer].xTiles} * layers[layer].yTiles;
    if (tiles != layer_tiles) refuse("count of " + std::to_string(tiles) + " tiles; layer " + std::to_string(layer) + " has " + std::to_string(layer_tiles));
    const std::uint32_t side = file.tileTable.tileLength / CELL_SIDE;
    if (cells != side * side) refuse("count of " + std::to_string(cells) + " cells a tile; a tile of " +
                                     std::to_string(file.tileTable.tileLength) + " pixels has " + std::to_string(side * side));
    if (entries == 0) refuse("codebook of 0 entries");
    if (values != CODEBOOK_VALUES) refuse("codebook of " + std::to_string(values) + " values an entry; " + std::to_string(CODEBOOK_VALUES));
    if (!std::isfinite(scale) || scale <= 0.f) refuse("scale " + std::to_string(scale) + "; finite and above 0");

    const std::size_t entry_bytes = std::size_t{values} * width;
    const std::size_t codebook_bytes = std::size_t{entries} * entry_bytes;
    if (codebook_bytes > all.size() - INDEX_HEADER_BYTES)
        refuse("codebook of " + std::to_string(codebook_bytes) + " bytes, past the file's " + std::to_string(all.size()));
    const auto codebook = all.subspan(INDEX_HEADER_BYTES, codebook_bytes);
    if (std::any_of(codebook.begin(), codebook.begin() + std::ptrdiff_t(entry_bytes), [](std::byte b) { return b != std::byte{0}; }))
        refuse("entry 0, which holds a nonzero value; entry 0 is all zero");

    const std::size_t table_at = INDEX_HEADER_BYTES + codebook_bytes;
    if (std::size_t{tiles} > (all.size() - table_at) / sizeof(std::uint64_t))
        refuse("offset table of " + std::to_string(tiles) + " tiles, past the file's " + std::to_string(all.size()) + " bytes");
    const std::size_t indices_at = table_at + std::size_t{tiles} * sizeof(std::uint64_t);
    const std::size_t tile_bytes = std::size_t{cells} * sizeof(std::uint16_t);
    std::vector<std::uint64_t> offsets(tiles);
    for (std::uint32_t tile = 0; tile < tiles; ++tile) {
        const auto offset = load<std::uint64_t>(all, table_at + std::size_t{tile} * sizeof(std::uint64_t));
        if (offset != 0 && (offset < indices_at || offset > all.size() || all.size() - offset < tile_bytes))
            refuse("tile " + std::to_string(tile) + " at byte " + std::to_string(offset) + ", outside bytes " + std::to_string(indices_at) +
                   " to " + std::to_string(all.size()) + " for " + std::to_string(tile_bytes) + " bytes of indices");
        offsets[tile] = offset;
    }
    files.entries = entries;
    files.values = values;
    files.dtype = dtype;
    files.scale = scale;
    files.cells = cells;
    files.codebook.assign(codebook.begin(), codebook.end());
    files.offsets = std::move(offsets);
    files.index_file = std::move(bytes);
}

/// The files of @p slide, refusing one whose files could not be read.
const CipherFiles& cipher_files_of(const Slide& slide)
{
    if (!slide) throw std::runtime_error("no slide was given");
    const CipherFiles& files = slide->cipher_files();
    if (files.refusal) throw std::runtime_error(*files.refusal);
    return files;
}
} // namespace

CipherFiles read_cipher_files(const std::filesystem::path& slide_path, const Iris::File::Abstraction::File& file) noexcept
{
    CipherFiles files;
    try {
        if (slide_path.empty() || file.tileTable.extent.layers.empty()) return files;
        files.layer = std::uint32_t(file.tileTable.extent.layers.size() - 1);
        std::filesystem::path model_path = slide_path, index_path = slide_path;
        auto model = read_file(model_path.replace_extension(".onnx"));
        auto index = read_file(index_path.replace_extension(".bin"));
        if (model) files.model = std::move(*model);
        if (index && files.model.empty()) refuse("codebook, which a slide carries only with a model; " + model_path.string() + " is missing");
        if (index) read_indices(files, std::move(*index), file);
    } catch (const std::exception& e) {
        files = CipherFiles {.refusal = std::string(e.what())};
    }
    return files;
}

// RTM Api_08
Result get_cipher(const CipherGetDesc& desc, CipherGetInfo& info) noexcept
{
    try {
        const CipherFiles& files = cipher_files_of(desc.slide);
        CipherGetInfo got {};
        if (files.model.empty() || desc.layer != files.layer) {
            info = got;
            return Result::success();
        }
        // The `.onnx` file's model serves the highest-resolution layer alone, under the one contract.
        got.layers = {.start = files.layer, .number = 1};
        got.model = {.contract = Iris::File::constants::ModelContracts::MODEL_CONTRACT_RGB_CORRECTIONS,
                     .serialized = Iris::Wrap_weak_buffer_fom_data(files.model.data(), files.model.size())};
        if (files.entries) {
            got.codebook = {.role = Iris::File::constants::CodebookRoles::CODEBOOK_ROLE_ADDED_AFTER_MODEL,
                            .entries = files.entries,
                            .values = files.values,
                            .dtype = files.dtype,
                            .scale = files.scale,
                            .stored = Iris::Wrap_weak_buffer_fom_data(files.codebook.data(), files.codebook.size())};
            got.tile_streams = Iris::File::constants::CipherStreams::CIPHER_STREAM_VQ_INDICES;
        }
        info = got;
        return Result::success();
    } catch (const std::exception& e) {
        return codec_failure(SlideError::SLIDE_INFO_UNREADABLE, std::string("the slide's cipher was not read: ") + e.what());
    }
}

// RTM Api_08
Result read_tile_indices(const TileReadDesc& desc, std::span<std::uint16_t> indices, TileIndicesInfo& info) noexcept
{
    const auto unreadable = [&desc](const std::string& why) {
        return codec_failure(SlideError::TILE_UNREADABLE, "layer " + std::to_string(desc.layer) + ", tile " +
                             std::to_string(desc.tile) + "'s VQ indices were not read: " + why);
    };
    try {
        const CipherFiles& files = cipher_files_of(desc.slide);
        TileReadInfo tile;   // refuses a layer or tile the slide does not have, as a tile read does
        if (const Result read = get_tile_read_info({.slide = desc.slide, .layer = desc.layer, .tile = desc.tile}, tile); read.failed())
            return read;
        if (tile.length % CELL_SIDE != 0)
            return unreadable("a tile length of " + std::to_string(tile.length) + " pixels, which 4 x 4 cells do not divide");
        const std::uint32_t side = tile.length / CELL_SIDE;
        const std::uint32_t cells = side * side;
        if (indices.size() < cells)
            return unreadable("a span of " + std::to_string(indices.size()) + " indices; the tile has " + std::to_string(cells) + " cells");
        const std::span<std::uint16_t> out = indices.first(cells);
        const bool stored = files.entries && desc.layer == files.layer && files.offsets[desc.tile] != 0;
        if (!stored) {
            std::fill(out.begin(), out.end(), std::uint16_t {0});
        } else {
            const std::span<const std::byte> bytes(files.index_file);
            const std::size_t at = std::size_t(files.offsets[desc.tile]);
            for (std::uint32_t cell = 0; cell < cells; ++cell) {
                const auto index = load<std::uint16_t>(bytes, at + std::size_t{cell} * sizeof(std::uint16_t));
                if (index >= files.entries)
                    return unreadable("cell " + std::to_string(cell) + " holds index " + std::to_string(index) + " of a codebook of " +
                                      std::to_string(files.entries));
                out[cell] = index;
            }
        }
        info = {.cells = cells, .stored = stored};
        return Result::success();
    } catch (const std::exception& e) {
        return unreadable(e.what());
    }
}
} // namespace IrisSlide
