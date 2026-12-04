/**
 * @file IrisSlideCipherAppend.cpp
 * @brief A slide's codec cipher appended to it in place (CipherStreamWriter_32.8,
 * CipherAppendPublic_32.14), and the version-2 index file read for the command line.
 *
 * RTM Encode_18, Api_09
 *
 * The Iris Slide Encoder is licensed under the MIT software license.
 */
#include "IrisSlidePriv.hpp"
#include "IrisSlideCipherAppend.hpp"
#include "IrisSlideIndexFile.hpp"
#include "IrisSlideRans.hpp"
#include "IrisSlideNetwork.hpp"   // Network::OUTPUTS, the contract's cell

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <concepts>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <string>
#include <system_error>
#include <type_traits>

#include "IrisBuffer.hpp"
#include "IrisCore.hpp"
#include "IrisMemory.hpp"
#include "IFE_Primitives.hpp"   // versioned_root, the root handle at the slide's own version

namespace IrisSlide {
namespace {
namespace File   = Iris::File;
namespace blocks = Iris::File::blocks;
using Iris::File::constants::CodebookDtypes;
using Iris::File::constants::CodebookRoles;
using Iris::File::constants::ModelContracts;
using HeaderBlock  = blocks::FILE_HEADER;
using SummaryBlock = blocks::FILE_SUMMARY;
using TableBlock   = blocks::TILE_TABLE;

/// The first IFE version with the codec cipher's entries, as IFE generates it (major << 16 | minor).
constexpr std::uint32_t FIRST_CIPHER_VERSION = blocks::CIPHER_ENTRIES::since;
using Cipher::CELL_SIDE;   ///< the side of a cell the contract's corrections and a codebook entry cover
/// Room past the run's own bytes for the blocks' headers, the stream offsets and each stream's
/// framing: a reservation, so only the pages written cost anything.
constexpr std::size_t   CAPACITY_SLACK = std::size_t{1} << 20;
constexpr std::size_t   FRAMING_A_TILE = 64;

/// What the slide's own blocks record, read from its mapping, so a failed append can put it back.
struct SlideFields {
    std::uint64_t file_size   = 0;
    std::uint32_t version     = 0;   // major << 16 | minor
    std::uint16_t major       = 0, minor = 0;
    std::uint32_t revision    = 0;
    File::Offset  tile_table  = File::constants::NULL_OFFSET;
    File::Offset  summary     = File::constants::NULL_OFFSET;
    File::Offset  cipher      = File::constants::NULL_OFFSET;
    File::Offset  run_offset  = File::constants::NULL_OFFSET;
    std::uint64_t run_size    = 0;
};

/// @p path mapped, its structure validated and lifted; throws naming the path and IFE's message.
File::Parser parsed(const std::filesystem::path& path, const File::Abstraction::File*& file)
{
    File::Parser parser;
    throw_if_failed(File::create_parser({.filepath = path}, parser));
    throw_if_failed(parser.validate_file_structure());
    throw_if_failed(parser.abstraction(file));
    return parser;
}

/// The fields an append changes, read through IFE's generated readers (D1), which know the version
/// each field arrived in: a 1.0 slide reads no FILE_SUMMARY and no CIPHER_RUN pair. @p base is the
/// mapping of a slide whose structure IFE validated, @p size its bytes.
SlideFields fields_of(const File::BYTE* base, std::size_t size)
{
    const HeaderBlock header = File::versioned_root(base, size);
    const TableBlock table = header.tile_table_offset();
    const SummaryBlock summary = header.summary_offset();   // empty in a slide without one, every 1.0 slide among them
    return {
        .file_size  = header.file_size(),
        .version    = header.__version,
        .major      = header.extension_major(),
        .minor      = header.extension_minor(),
        .revision   = header.file_revision(),
        .tile_table = table.__offset,
        .summary    = summary.__offset,
        .cipher     = table.cipher_offset().__offset,
        .run_offset = summary.cipher_run_offset().__offset,
        .run_size   = summary.cipher_run_size().value_or(0),
    };
}

/// A stored codebook value's width for @p dtype; 0 for a type IFE does not define.
std::size_t value_bytes(CodebookDtypes dtype) noexcept
{
    switch (dtype) {
        case CodebookDtypes::CODEBOOK_INT8: return 1;
        case CodebookDtypes::CODEBOOK_FP16: return 2;
        case CodebookDtypes::CODEBOOK_DTYPE_UNDEFINED: break;
    }
    return 0;
}

std::span<const File::BYTE> bytes_of(const Iris::Buffer& buffer) noexcept
{
    if (!buffer) return {};
    return {static_cast<const File::BYTE*>(buffer->data()), buffer->size()};
}

/// @p value stored at @p offset of @p file, little-endian through IFE's store (D1).
template <std::unsigned_integral T>
void write_at(std::fstream& file, std::uint64_t offset, T value)
{
    std::array<File::BYTE, sizeof(T)> bytes {};
    File::store<T>(bytes.data(), value);
    file.seekp(static_cast<std::streamoff>(offset));
    file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

/// The slide's header, FILE_SUMMARY's CIPHER_RUN pair and the tile table's CIPHER_OFFSET put back as
/// @p fields recorded them, and its appended bytes cut off, so a failed append leaves the slide as it
/// found it. Called after the mapping is closed, which Windows needs before the file is resized.
/// Returns why the slide could not be put back, naming the path and the step, or an empty string.
std::string put_back(const std::filesystem::path& path, const SlideFields& fields) noexcept
{
    try {
        std::fstream slide(path, std::ios::in | std::ios::out | std::ios::binary);
        if (!slide) return path.string() + " could not be opened to put back its header";
        write_at<std::uint64_t>(slide, fields.tile_table + TableBlock::offset::CIPHER_OFFSET, fields.cipher);
        if (fields.summary != File::constants::NULL_OFFSET) {
            write_at<std::uint64_t>(slide, fields.summary + SummaryBlock::offset::CIPHER_RUN_OFFSET, fields.run_offset);
            write_at<std::uint64_t>(slide, fields.summary + SummaryBlock::offset::CIPHER_RUN_SIZE, fields.run_size);
        }
        write_at<std::uint64_t>(slide, HeaderBlock::offset::FILE_SIZE, fields.file_size);
        write_at<std::uint32_t>(slide, HeaderBlock::offset::FILE_REVISION, fields.revision);
        slide.close();
        if (slide.fail()) return path.string() + "'s header could not be written back";
        std::error_code resized;
        std::filesystem::resize_file(path, fields.file_size, resized);
        if (resized)
            return path.string() + " could not be cut back to " + std::to_string(fields.file_size) + " bytes: " + resized.message();
        return {};
    } catch (const std::exception& error) {
        return path.string() + " could not be put back: " + error.what();
    }
}

/// Each tile's stream coded: its lanes' runs in `lanes`, over bytes `scratch` holds.
struct CodedTiles {
    std::vector<std::vector<std::uint8_t>>              scratch;
    std::vector<std::vector<std::span<const std::uint8_t>>> lanes;
    std::vector<File::CipherTileLanes>                  tiles;
    std::vector<std::uint16_t>                          frequencies;
    std::uint8_t                                        precision = 0;
    std::uint32_t                                       stored = 0;
    std::size_t                                         bytes  = 0;
};

CodedTiles coded(const CipherAppendDesc& desc)
{
    const std::uint32_t entries = desc.codebook.entries;
    std::vector<std::uint64_t> counts(entries, 0);
    for (const auto& tile : desc.tile_indices)
        for (const RansSymbol index : tile) ++counts[index];   // indices checked below the codebook by the caller
    CodedTiles out;
    out.precision   = rans_precision_for(entries);
    out.frequencies = rans_frequencies_from_counts(counts, out.precision);
    const RansTable table(out.precision, out.frequencies);
    const std::size_t tiles = desc.tile_indices.size();
    out.scratch.resize(tiles);
    out.lanes.resize(tiles);
    out.tiles.resize(tiles);
    for (std::size_t tile = 0; tile < tiles; ++tile) {
        const auto indices = desc.tile_indices[tile];
        if (indices.empty()) continue;
        out.scratch[tile].resize(rans_scratch_bytes(indices.size(), std::size_t{desc.lanes}));
        out.lanes[tile].resize(desc.lanes);
        encode_rans_lanes(table, indices, out.scratch[tile], out.lanes[tile]);
        out.tiles[tile] = out.lanes[tile];
        for (const auto& lane : out.lanes[tile]) out.bytes += lane.size();
        ++out.stored;
    }
    return out;
}

[[noreturn]] void refuse(const CipherAppendDesc& desc, const std::string& why)
{
    throw std::invalid_argument("the cipher for " + desc.slide.string() + " was not appended: " + why);
}

/// The checks that need nothing read.
void check_desc(const CipherAppendDesc& desc)
{
    if (desc.layers.number == 0) refuse(desc, "it serves no layers");
    if (bytes_of(desc.model.serialized).empty()) refuse(desc, "it has no model");
    if (desc.model.contract == ModelContracts::MODEL_CONTRACT_UNDEFINED || File::constants::member_name(desc.model.contract).empty())
        refuse(desc, "model contract " + std::to_string(static_cast<unsigned>(desc.model.contract)) + " names no contract IFE defines");
    if (desc.lanes == 0) refuse(desc, "0 lanes; 1 to " + std::to_string(RANS_LANES_MAX));
    const Cipher::Codebook& book = desc.codebook;
    if (book.role == CodebookRoles::CODEBOOK_ROLE_UNDEFINED) {
        if (!desc.tile_indices.empty() || !desc.tile_lanes.empty()) refuse(desc, "it has tile indices and no codebook");
        return;
    }
    if (File::constants::member_name(book.role).empty())
        refuse(desc, "codebook role " + std::to_string(static_cast<unsigned>(book.role)) + " names no role IFE defines");
    const std::size_t width = value_bytes(book.dtype);
    if (width == 0) refuse(desc, "codebook type " + std::to_string(static_cast<unsigned>(book.dtype)) + "; int8 or fp16");
    if (book.entries < RANS_SYMBOLS_MIN || book.entries > RANS_SYMBOLS_MAX)
        refuse(desc, "a codebook of " + std::to_string(book.entries) + " entries; " + std::to_string(RANS_SYMBOLS_MIN) + " to " +
                     std::to_string(RANS_SYMBOLS_MAX));
    if (book.values == 0) refuse(desc, "a codebook of 0 values an entry");
    if (!std::isfinite(book.multiplier) || book.multiplier <= 0.f) refuse(desc, "codebook multiplier " + std::to_string(book.multiplier) + "; finite and above 0");
    const auto stored = bytes_of(book.stored);
    const std::size_t entry_bytes = std::size_t{book.values} * width;
    if (stored.size() != std::size_t{book.entries} * entry_bytes)
        refuse(desc, "a codebook of " + std::to_string(stored.size()) + " bytes; " + std::to_string(book.entries) + " entries of " +
                     std::to_string(book.values) + " values of " + std::to_string(width) + " bytes are " +
                     std::to_string(std::size_t{book.entries} * entry_bytes));
    if (std::any_of(stored.begin(), stored.begin() + static_cast<std::ptrdiff_t>(entry_bytes), [](File::BYTE b) { return b != 0; }))
        refuse(desc, "codebook entry 0 holds a nonzero value; entry 0 is all zero");
}

/// The checks against the slide: the layers, their tiles and each tile's cells.
void check_against(const CipherAppendDesc& desc, const File::Abstraction::File& file)
{
    const auto& layers = file.tileTable.extent.layers;
    const std::uint64_t last = std::uint64_t{desc.layers.start} + desc.layers.number - 1;
    if (last >= layers.size())
        refuse(desc, "layers " + std::to_string(desc.layers.start) + " to " + std::to_string(last) + " of a slide of " +
                     std::to_string(layers.size()));
    if (desc.codebook.role == CodebookRoles::CODEBOOK_ROLE_UNDEFINED) return;
    std::uint64_t tiles = 0;
    for (std::uint64_t layer = desc.layers.start; layer <= last; ++layer)
        tiles += std::uint64_t{layers[layer].xTiles} * layers[layer].yTiles;
    if (!desc.tile_lanes.empty()) {   // coded already: the table is checked when it is built
        if (!desc.tile_indices.empty()) refuse(desc, "it has both tile indices and coded tiles");
        if (desc.tile_lanes.size() != tiles)
            refuse(desc, "coded streams for " + std::to_string(desc.tile_lanes.size()) + " tiles; its layers have " + std::to_string(tiles));
        if (desc.frequencies.size() != desc.codebook.entries)
            refuse(desc, "a table of " + std::to_string(desc.frequencies.size()) + " frequencies for a codebook of " +
                         std::to_string(desc.codebook.entries));
        try {
            (void)RansTable(desc.precision, desc.frequencies);
        } catch (const std::exception& e) {
            refuse(desc, std::string("its table: ") + e.what());
        }
        return;
    }
    if (desc.tile_indices.size() != tiles)
        refuse(desc, "indices for " + std::to_string(desc.tile_indices.size()) + " tiles; its layers have " + std::to_string(tiles));
    const std::uint32_t length = file.tileTable.tileLength;
    if (length % CELL_SIDE != 0) refuse(desc, "a tile length of " + std::to_string(length) + ", which 4 x 4 cells do not divide");
    const std::size_t cells = Network::cells_of(length);
    for (std::size_t tile = 0; tile < desc.tile_indices.size(); ++tile) {
        const auto indices = desc.tile_indices[tile];
        if (indices.empty()) continue;
        if (indices.size() != cells)
            refuse(desc, "tile " + std::to_string(tile) + " has " + std::to_string(indices.size()) + " indices; its cells are " +
                         std::to_string(cells));
        const auto past = std::find_if(indices.begin(), indices.end(), [entries = desc.codebook.entries](RansSymbol i) { return i >= entries; });
        if (past != indices.end())
            refuse(desc, "tile " + std::to_string(tile) + "'s cell " + std::to_string(past - indices.begin()) + " holds index " +
                         std::to_string(*past) + " of a codebook of " + std::to_string(desc.codebook.entries));
    }
}

static_assert(CIPHER_LANES_DEFAULT == RANS_LANES_DEFAULT, "the public default is the coder's");
static_assert(std::is_same_v<RansSymbol, std::uint16_t>, "a public index is a coder symbol");

[[noreturn]] void refuse_index(const std::string& what)
{
    throw std::invalid_argument("the index file's " + what);
}

/// The cipher written into the slide's mapping and the slide read back as a reader finds it: the
/// part of an append that changes the slide. Fills @p info.
void write_and_read_back(const CipherAppendDesc& desc, const SlideFields& fields, const File::CipherEntryInfo& entry,
                         std::size_t capacity, CipherAppendInfo& info)
{
    {
        Iris::Memory memory;
        const Iris::Result mapped = Iris::create_memory({.capacity = capacity, .filepath = desc.slide}, memory);
        if (mapped.failed()) throw std::runtime_error(desc.slide.string() + " could not be mapped to write: " + mapped.message);
        File::CipherRunPlacement placed {};
        {
            const File::Builder builder = File::Builder::create({.memory = &memory, .head = fields.file_size});
            throw_if_failed(builder.append_cipher(std::span(&entry, 1), placed));   // IFE's failure as IFE returned it (D12)
        }
        // FILE_SIZE, the revision and FILE_SUMMARY's run, then the tile table's pointer to the cipher,
        // the write that makes it the slide's: until then a reader finds none. IFE's Builder appends
        // and has no call that edits a block already written; its append_cipher leaves these fields
        // to the caller, and each is stored at IFE's generated offset through IFE's store (D1).
        File::BYTE* base = memory.base();
        File::store<std::uint64_t>(base + HeaderBlock::offset::FILE_SIZE, placed.at + placed.total);
        File::store<std::uint32_t>(base + HeaderBlock::offset::FILE_REVISION, fields.revision + 1);
        if (fields.summary != File::constants::NULL_OFFSET) {   // FILE_SUMMARY is optional; its pair, when it is there
            File::store<std::uint64_t>(base + fields.summary + SummaryBlock::offset::CIPHER_RUN_OFFSET, placed.at);
            File::store<std::uint64_t>(base + fields.summary + SummaryBlock::offset::CIPHER_RUN_SIZE, placed.runSize);
        }
        File::store<std::uint64_t>(base + fields.tile_table + TableBlock::offset::CIPHER_OFFSET, placed.at);
        memory.close();
        // Closed first, then resized by path: the one order Windows allows (IrisMemory.hpp).
        std::filesystem::resize_file(desc.slide, placed.at + placed.total);
        info.at = placed.at;
        info.run_size = placed.runSize;
        info.total = placed.total;
    }
    // The slide as a reader finds it: valid, the entry where it was written.
    const File::Abstraction::File* file = nullptr;
    const File::Parser parser = parsed(desc.slide, file);
    std::optional<File::CipherEntryView> view;
    throw_if_failed(parser.cipher_entry(desc.layers.start, view));   // IFE's failure as IFE returned it (D12)
    const bool has_codebook = entry.codebook != nullptr;
    if (!view || !view->model || view->model->bytes.size() != entry.model.size() || has_codebook != view->codebook.has_value())
        throw std::runtime_error(desc.slide.string() + " does not read back the cipher written");
}
/// The append, throwing std::invalid_argument for what it refuses before writing and
/// std::runtime_error, after putting the slide back, for what fails after.
CipherAppendInfo append(const CipherAppendDesc& desc)
{
    check_desc(desc);
    SlideFields fields;
    {
        // The mapping is released at the end of this scope, before the slide is written.
        const File::Abstraction::File* file = nullptr;
        const File::Parser parser = parsed(desc.slide, file);
        fields = fields_of(parser.data(), parser.size());
        if (fields.version < FIRST_CIPHER_VERSION)
            refuse(desc, "the slide is IFE " + std::to_string(fields.major) + "." + std::to_string(fields.minor) +
                         ", before the codec cipher of 1.1");
        if (fields.cipher != File::constants::NULL_OFFSET)
            refuse(desc, "the slide already carries a cipher, at offset " + std::to_string(fields.cipher) + "; a slide has one");
        if (fields.file_size != parser.size())
            refuse(desc, "the slide records " + std::to_string(fields.file_size) + " bytes in FILE_SIZE and holds " +
                         std::to_string(parser.size()));
        check_against(desc, *file);
    }

    const bool has_codebook = desc.codebook.role != CodebookRoles::CODEBOOK_ROLE_UNDEFINED;
    CodedTiles streams = has_codebook && desc.tile_lanes.empty() ? coded(desc) : CodedTiles {};
    if (has_codebook && !desc.tile_lanes.empty()) {   // coded by the caller as it went
        streams.precision = desc.precision;
        streams.frequencies.assign(desc.frequencies.begin(), desc.frequencies.end());
        streams.tiles.assign(desc.tile_lanes.begin(), desc.tile_lanes.end());
        for (const auto& tile : desc.tile_lanes) {
            if (tile.empty()) continue;
            ++streams.stored;
            for (const auto& lane : tile) streams.bytes += lane.size();
        }
    }
    const auto model = bytes_of(desc.model.serialized);
    const auto stored = bytes_of(desc.codebook.stored);
    const File::CipherCodebookInfo book {
        .k = desc.codebook.entries, .d = desc.codebook.values, .role = desc.codebook.role, .dtype = desc.codebook.dtype,
        .multiplier = desc.codebook.multiplier, .values = stored, .precision = streams.precision, .frequencies = streams.frequencies,
        .tiles = streams.tiles};
    const File::CipherEntryInfo entry {
        .firstLayer = static_cast<std::uint16_t>(desc.layers.start),
        .lastLayer  = static_cast<std::uint16_t>(desc.layers.start + desc.layers.number - 1),
        .contract   = desc.model.contract, .model = model, .codebook = has_codebook ? &book : nullptr};
    const std::size_t capacity = static_cast<std::size_t>(fields.file_size) + model.size() + stored.size() + streams.bytes +
                                 streams.tiles.size() * FRAMING_A_TILE + streams.frequencies.size() * 2 + CAPACITY_SLACK;

    CipherAppendInfo info {.stored_tiles = streams.stored, .precision = streams.precision};
    try {
        write_and_read_back(desc, fields, entry, capacity, info);
    } catch (const std::exception& error) {
        // The slide put back as it was found; one that could not be is named beside the failure.
        const std::string unrestored = put_back(desc.slide, fields);
        if (!unrestored.empty()) throw std::runtime_error(std::string(error.what()) + "; and " + unrestored);
        throw;
    }
    return info;
}
}  // namespace

// RTM Encode_18, Api_09
Result append_cipher(const CipherAppendDesc& desc, CipherAppendInfo& info) noexcept
{
    try {
        info = append(desc);
        return Result::success();
    } catch (const ResultFailure& failure) {   // IFE's own domain and code (D12)
        return failure.result();
    } catch (const std::exception& e) {
        return codec_failure(SlideError::ENCODER_FAILED, e.what());
    } catch (...) {
        return codec_failure(SlideError::ENCODER_FAILED, "append_cipher: an unknown exception");
    }
}

namespace {
/// Each field's byte offset in an index file's header, every field little-endian (IrisSlideIndexFile.hpp).
struct IndexHeaderAt {
    static constexpr std::size_t VERSION = 4, LAYER = 6, ENTRIES = 8, VALUES = 12, DTYPE = 14, MULTIPLIER = 16, TILES = 20,
                                 CELLS = 24, END = 28;
};
}  // namespace

IndexFile read_index_file(const std::filesystem::path& path, const File::Abstraction::File& file)
{
    using At = IndexHeaderAt;
    constexpr std::array<std::uint8_t, 4> MAGIC {'I', 'R', 'V', 'Q'};
    constexpr std::uint16_t VERSION = 2;
    constexpr std::size_t   HEADER_BYTES = At::END;   // MAGIC to CELLS
    constexpr std::uint16_t CONTRACT_VALUES = Network::OUTPUTS;   // RGB of a cell, MODEL_CONTRACT_RGB_CORRECTIONS

    std::ifstream stream(path, std::ios::binary);
    if (!stream) throw std::invalid_argument(path.string() + " could not be read");
    const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    const std::span<const std::uint8_t> all(bytes);
    if (all.size() < HEADER_BYTES)
        refuse_index("header: a file of " + std::to_string(all.size()) + " bytes; " + std::to_string(HEADER_BYTES) + " at least");
    if (!std::equal(MAGIC.begin(), MAGIC.end(), all.begin())) refuse_index("magic; IRVQ");
    const auto version = File::load<std::uint16_t>(all.data() + At::VERSION);
    if (version != VERSION) refuse_index("version " + std::to_string(version) + "; " + std::to_string(VERSION));
    IndexFile out;
    out.layer = File::load<std::uint16_t>(all.data() + At::LAYER);
    out.entries = File::load<std::uint32_t>(all.data() + At::ENTRIES);
    out.values = File::load<std::uint16_t>(all.data() + At::VALUES);
    const auto dtype_stored = File::load<std::uint16_t>(all.data() + At::DTYPE);
    out.multiplier = File::load<float>(all.data() + At::MULTIPLIER);
    const std::uint32_t tiles = File::load<std::uint32_t>(all.data() + At::TILES);
    const std::uint32_t cells = File::load<std::uint32_t>(all.data() + At::CELLS);
    using DtypeValue = std::underlying_type_t<CodebookDtypes>;
    const bool is_dtype_width = dtype_stored <= std::numeric_limits<DtypeValue>::max();
    out.dtype = is_dtype_width ? CodebookDtypes(dtype_stored) : CodebookDtypes::CODEBOOK_DTYPE_UNDEFINED;
    const std::size_t width = value_bytes(out.dtype);
    if (width == 0) refuse_index("codebook type " + std::to_string(dtype_stored) + "; 1 (int8) or 2 (fp16)");

    const auto& layers = file.tileTable.extent.layers;
    if (out.layer >= layers.size()) refuse_index("layer " + std::to_string(out.layer) + "; the slide has " + std::to_string(layers.size()));
    const std::uint64_t layer_tiles = std::uint64_t{layers[out.layer].xTiles} * layers[out.layer].yTiles;
    if (tiles != layer_tiles)
        refuse_index("count of " + std::to_string(tiles) + " tiles; layer " + std::to_string(out.layer) + " has " + std::to_string(layer_tiles));
    const std::uint32_t tile_cells = Network::cells_of(file.tileTable.tileLength);
    if (cells != tile_cells)
        refuse_index("count of " + std::to_string(cells) + " cells a tile; a tile of " + std::to_string(file.tileTable.tileLength) +
                     " pixels has " + std::to_string(tile_cells));
    if (out.entries == 0) refuse_index("codebook of 0 entries");
    if (out.values != CONTRACT_VALUES)
        refuse_index("codebook of " + std::to_string(out.values) + " values an entry; " + std::to_string(CONTRACT_VALUES));
    if (!std::isfinite(out.multiplier) || out.multiplier <= 0.f) refuse_index("multiplier " + std::to_string(out.multiplier) + "; finite and above 0");

    const std::size_t entry_bytes = std::size_t{out.values} * width;
    const std::size_t codebook_bytes = std::size_t{out.entries} * entry_bytes;
    if (codebook_bytes > all.size() - HEADER_BYTES)
        refuse_index("codebook of " + std::to_string(codebook_bytes) + " bytes, past the file's " + std::to_string(all.size()));
    const auto codebook = all.subspan(HEADER_BYTES, codebook_bytes);
    if (std::any_of(codebook.begin(), codebook.begin() + static_cast<std::ptrdiff_t>(entry_bytes), [](std::uint8_t b) { return b != 0; }))
        refuse_index("entry 0, which holds a nonzero value; entry 0 is all zero");
    out.codebook.assign(codebook.begin(), codebook.end());

    const std::size_t table_at = HEADER_BYTES + codebook_bytes;
    if (std::size_t{tiles} > (all.size() - table_at) / sizeof(std::uint64_t))
        refuse_index("offset table of " + std::to_string(tiles) + " tiles, past the file's " + std::to_string(all.size()) + " bytes");
    const std::size_t indices_at = table_at + std::size_t{tiles} * sizeof(std::uint64_t);
    const std::size_t tile_bytes = std::size_t{cells} * sizeof(std::uint16_t);
    out.tiles.resize(tiles);
    for (std::uint32_t tile = 0; tile < tiles; ++tile) {
        const auto offset = File::load<std::uint64_t>(all.data() + table_at + std::size_t{tile} * sizeof(std::uint64_t));
        if (offset == 0) continue;
        if (offset < indices_at || offset > all.size() || all.size() - offset < tile_bytes)
            refuse_index("tile " + std::to_string(tile) + " at byte " + std::to_string(offset) + ", outside bytes " +
                         std::to_string(indices_at) + " to " + std::to_string(all.size()) + " for " + std::to_string(tile_bytes) +
                         " bytes of indices");
        auto& indices = out.tiles[tile];
        indices.resize(cells);
        for (std::uint32_t cell = 0; cell < cells; ++cell) {
            const auto index = File::load<std::uint16_t>(all.data() + std::size_t(offset) + std::size_t{cell} * sizeof(std::uint16_t));
            if (index >= out.entries)
                refuse_index("tile " + std::to_string(tile) + "'s cell " + std::to_string(cell) + ", which holds index " +
                             std::to_string(index) + " of a codebook of " + std::to_string(out.entries));
            indices[cell] = index;
        }
    }
    return out;
}

}  // namespace IrisSlide
