// RTM Api_08
//
// A slide's cipher read through IFE's Parser, each tile's VQ indices decoded by Iris-Slide's rANS
// coder from the lanes IFE slices.
#include <algorithm>
#include <array>
#include "IrisSlidePriv.hpp"
#include "IrisSlideCipher.hpp"
#include "IrisSlideNetwork.hpp"   // cells_of, the tile's cells

namespace IrisSlide {
namespace {
using Cipher::CELL_SIDE;
using Iris::File::constants::CipherStreams;

/// The row of the entropy tables a VQ index stream codes with (IFE spec, Cipher Entropy Tables).
constexpr std::uint16_t VQ_INDEX_ROW = 0;

/// Row VQ_INDEX_ROW of @p tables into @p table, its frequencies read through IFE's lens over the
/// block; a row the lens refuses is IFE's failure as IFE returned it (ARCHITECTURE D12).
Iris::Result table_of(const Iris::File::CipherEntryView::EntropyTables& tables, std::shared_ptr<const RansTable>& table)
{
    std::uint32_t symbols = 0;
    const Iris::Result counted = tables.symbols(VQ_INDEX_ROW, symbols);
    if (counted.failed()) return counted;
    std::vector<std::uint16_t> frequencies(symbols);
    for (std::uint32_t symbol = 0; symbol < symbols; ++symbol) {
        const Iris::Result read = tables.frequency(VQ_INDEX_ROW, symbol, frequencies[symbol]);
        if (read.failed()) return read;
    }
    table = std::make_shared<const RansTable>(tables.precision, frequencies);
    return Iris::Result::success();
}

/// The cipher of @p slide, through @p cipher; a slide whose cipher could not be read is refused with
/// the failure its open recorded, an IFE failure as IFE returned it (ARCHITECTURE D12).
Result cipher_of(const Slide& slide, const SlideCipher*& cipher)
{
    if (!slide) return codec_failure(SlideError::SLIDE_INFO_UNREADABLE, "the slide's cipher was not read: no slide was given");
    if (slide->cipher().refusal) return *slide->cipher().refusal;
    cipher = &slide->cipher();
    return Result::success();
}
} // namespace

SlideCipher read_slide_cipher(const Iris::File::Parser& parser, const Iris::File::Abstraction::File& file) noexcept
{
    SlideCipher cipher;
    try {
        const std::size_t layers = file.tileTable.extent.layers.size();
        cipher.layers.resize(layers);
        for (std::uint32_t layer = 0; layer < layers; ++layer) {
            LayerCipher& here = cipher.layers[layer];
            // IFE's failure is kept as IFE returned it, its code naming the block and byte (D12).
            if (const Iris::Result read = parser.cipher_entry(layer, here.entry); read.failed())
                return SlideCipher {.refusal = read};
            if (!here.entry || here.entry->streams != CipherStreams::CIPHER_STREAM_VQ_INDICES) continue;
            if (!here.entry->entropyTables)
                throw std::runtime_error("layer " + std::to_string(layer) + "'s VQ index streams have no entropy tables");
            // An entry serving several layers is looked up for each; its table is built once.
            const LayerCipher* below = layer > 0 ? &cipher.layers[layer - 1] : nullptr;
            if (below && below->table && below->entry->firstLayer == here.entry->firstLayer) {
                here.table = below->table;
                continue;
            }
            const Iris::Result built = table_of(*here.entry->entropyTables, here.table);   // IFE's failure as IFE returned it (D12)
            if (built.failed()) return SlideCipher {.refusal = built};
        }
    } catch (const std::exception& e) {
        cipher = SlideCipher {.refusal = codec_failure(SlideError::SLIDE_INFO_UNREADABLE,
                                                       std::string("the slide's cipher was not read: ") + e.what())};
    }
    return cipher;
}

// RTM Api_08
Result get_cipher(const CipherGetDesc& desc, CipherGetInfo& info) noexcept
{
    try {
        const SlideCipher* read = nullptr;
        if (const Result refused = cipher_of(desc.slide, read); refused.failed()) return refused;
        const SlideCipher& cipher = *read;
        CipherGetInfo got {};
        if (desc.layer >= cipher.layers.size() || !cipher.layers[desc.layer].entry) {
            info = got;
            return Result::success();
        }
        const Iris::File::CipherEntryView& entry = *cipher.layers[desc.layer].entry;
        got.layers = {.start = entry.firstLayer, .number = std::uint32_t{entry.lastLayer} - entry.firstLayer + 1U};
        // A slot left empty empties every slot after it: a codebook is carried only with a model, and
        // tile streams only with a codebook.
        if (entry.model) {
            got.model = {.contract = entry.model->contract,
                         .serialized = Iris::Wrap_weak_buffer_fom_data(entry.model->bytes.data(), entry.model->bytes.size())};
            if (entry.codebook) {
                got.codebook = {.role = entry.codebook->role,
                                .entries = entry.codebook->k,
                                .values = entry.codebook->d,
                                .dtype = entry.codebook->dtype,
                                .multiplier = entry.codebook->multiplier,
                                .stored = Iris::Wrap_weak_buffer_fom_data(entry.codebook->values.data(),
                                                                          entry.codebook->values.size())};
                if (entry.streams) got.tile_streams = *entry.streams;
            }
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
        const SlideCipher* read_cipher = nullptr;
        if (const Result refused = cipher_of(desc.slide, read_cipher); refused.failed()) return refused;
        const SlideCipher& cipher = *read_cipher;
        TileReadInfo tile;   // refuses a layer or tile the slide does not have, as a tile read does
        if (const Result read = get_tile_read_info({.slide = desc.slide, .layer = desc.layer, .tile = desc.tile}, tile); read.failed())
            return read;
        if (tile.length % CELL_SIDE != 0)
            return unreadable("a tile length of " + std::to_string(tile.length) + " pixels, which 4 x 4 cells do not divide");
        const std::uint32_t cells = Network::cells_of(tile.length);
        if (indices.size() < cells)
            return unreadable("a span of " + std::to_string(indices.size()) + " indices; the tile has " + std::to_string(cells) + " cells");
        const std::span<std::uint16_t> out = indices.first(cells);

        const LayerCipher& layer = cipher.layers[desc.layer];
        std::array<std::span<const Iris::File::BYTE>, RANS_LANES_MAX> lanes {};
        std::uint8_t count = 0;
        if (layer.entry && layer.entry->streams) {
            if (*layer.entry->streams != CipherStreams::CIPHER_STREAM_VQ_INDICES)
                return unreadable("stream format " + std::to_string(static_cast<unsigned>(*layer.entry->streams)) + ", which holds no VQ indices");
            // IFE's failure as IFE returned it (D12).
            const Result sliced = desc.slide->get_slide_parser().cipher_lanes(desc.layer, desc.tile, lanes, count);
            if (sliced.failed()) return sliced;
        }
        if (count == 0) {
            std::fill(out.begin(), out.end(), std::uint16_t {0});
        } else {
            // Every symbol the table holds is below the codebook's K: IFE checks row 0's count is K.
            decode_rans_lanes(*layer.table, std::span(lanes.data(), count), out);
        }
        info = {.cells = cells, .stored = count != 0};
        return Result::success();
    } catch (const std::exception& e) {
        return unreadable(e.what());
    }
}
} // namespace IrisSlide
