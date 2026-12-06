// RTM Api_08
//
// A slide's cipher read through IFE's Parser, each tile's VQ indices decoded by Iris-Slide's rANS
// coder from the lanes IFE slices.
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>
#include "IrisSlidePriv.hpp"
#include "IrisSlideCipher.hpp"
#include "IrisSlideCell.hpp"   // cells_of, the tile's cells
#include "IFE_Bytes.hpp"       // half_to_float, a binary16 codebook's values
#if IRIS_SLIDE_ONNX_RUNTIME
#include "IrisSlideOnnx.hpp"
#endif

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

#if IRIS_SLIDE_ONNX_RUNTIME
/// @p entry's model loaded into @p layer for tiles @p tile_length a side, ONNX Runtime choosing the
/// device; a model ONNX Runtime refuses is left null with the reason in the layer's model_refusal, so
/// its layers read as decoded and get_cipher says why.
void load_model (const Iris::File::CipherEntryView& entry, std::uint32_t tile_length, LayerCipher& layer) noexcept
{
    try {
        layer.model = std::make_shared<const OnnxModel>(std::span(entry.model->bytes.data(), entry.model->bytes.size()), tile_length,
                                                        OnnxDevice::CHOSEN_BY_RUNTIME);
    } catch (const std::exception& e) {
        layer.model_refusal = e.what();
    }
}
#endif

/// Tile @p tile of layer @p layer's VQ indices into @p out, one a cell, entry 0 where the tile stores
/// none; whether it stores any.
bool decoded_indices (const Slide_t& slide, const LayerCipher& cipher, std::uint32_t layer, std::uint32_t tile, std::span<std::uint16_t> out)
{
    std::array<std::span<const Iris::File::BYTE>, RANS_LANES_MAX> lanes {};
    std::uint8_t count = 0;
    if (cipher.entry && cipher.entry->streams) {
        if (*cipher.entry->streams != CipherStreams::CIPHER_STREAM_VQ_INDICES)
            throw std::runtime_error("stream format " + std::to_string(static_cast<unsigned>(*cipher.entry->streams)) + ", which holds no VQ indices");
        // IFE's failure as IFE returned it (D12).
        if (const Result sliced = slide.get_slide_parser().cipher_lanes(layer, tile, lanes, count); sliced.failed()) throw ResultFailure(sliced);
    }
    if (count == 0) std::fill(out.begin(), out.end(), std::uint16_t {0});
    else decode_rans_lanes(*cipher.table, std::span(lanes.data(), count), out);   // every symbol is below the codebook's K: IFE checks row 0's count is K
    return count != 0;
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
#if IRIS_SLIDE_ONNX_RUNTIME
            // An entry serving several layers is looked up for each; its model is loaded once.
            if (here.entry && here.entry->model) {
                const LayerCipher* before = layer > 0 ? &cipher.layers[layer - 1] : nullptr;
                const bool shared = before && before->entry && before->entry->firstLayer == here.entry->firstLayer;
                if (shared) {
                    here.model = before->model;
                    here.model_refusal = before->model_refusal;
                } else {
                    load_model(*here.entry, file.tileTable.tileLength, here);
                }
            }
#endif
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
        got.model_refusal = cipher.layers[desc.layer].model_refusal;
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
        const std::uint32_t cells = Model::cells_of(tile.length);
        if (indices.size() < cells)
            return unreadable("a span of " + std::to_string(indices.size()) + " indices; the tile has " + std::to_string(cells) + " cells");
        const std::span<std::uint16_t> out = indices.first(cells);

        const bool stored = decoded_indices(*desc.slide, cipher.layers[desc.layer], desc.layer, desc.tile, out);
        info = {.cells = cells, .stored = stored};
        return Result::success();
    } catch (const ResultFailure& failure) {
        return failure.result();   // IFE's failure as IFE returned it (D12)
    } catch (const std::exception& e) {
        return unreadable(e.what());
    }
}
// RTM Api_08
double codebook_value (const Iris::File::CipherEntryView::Codebook& codebook, std::uint16_t index, std::size_t k) noexcept
{
    const std::size_t at = std::size_t{index} * codebook.d + k;
    if (codebook.dtype == Iris::File::constants::CodebookDtypes::CODEBOOK_INT8)
        return static_cast<double>(static_cast<std::int8_t>(codebook.values[at])) * double{codebook.multiplier};
    return static_cast<double>(Iris::File::half_to_float(static_cast<std::uint16_t>(codebook.values[at * 2] | (codebook.values[at * 2 + 1] << 8U))));
}

// RTM Api_04, Api_08
TileCorrection read_correction (const Slide_t& slide, const TileReadDesc& desc) noexcept
{
    const SlideCipher& cipher = slide.cipher();
    const bool has_model = !cipher.refusal && desc.layer < cipher.layers.size() && cipher.layers[desc.layer].model;
    return desc.correction == TileCorrection::CIPHER && has_model ? TileCorrection::CIPHER : TileCorrection::DECODED;
}

// RTM Api_04, Api_08
void correct_tile (const Slide_t& slide, const TileReadDesc& desc, const TileReadInfo& info, Buffer& pixels)
{
#if IRIS_SLIDE_ONNX_RUNTIME
    const LayerCipher& layer = slide.cipher().layers.at(desc.layer);
    const std::uint32_t length = info.length;
    const bool has_alpha = info.format == Iris::FORMAT_R8G8B8A8 || info.format == Iris::FORMAT_B8G8R8A8;
    const bool is_bgr = info.format == Iris::FORMAT_B8G8R8 || info.format == Iris::FORMAT_B8G8R8A8;
    const std::size_t stride = has_alpha ? RGBA_BYTES : RGB_BYTES, pixel_count = std::size_t{length} * length;
    auto* bytes = static_cast<std::uint8_t*>(pixels->data());
    // The tile as the model takes it, RGB8 in row order.
    std::vector<std::uint8_t> rgb(Model::tile_bytes(length));
    for (std::size_t p = 0; p < pixel_count; ++p)
        for (std::size_t ch = 0; ch < RGB_BYTES; ++ch) rgb[p * RGB_BYTES + ch] = bytes[p * stride + (is_bgr ? RGB_BYTES - 1 - ch : ch)];
    std::vector<float> corrections(rgb.size());
    layer.model->run(rgb, corrections);
    std::vector<std::uint16_t> indices(Model::cells_of(length));
    decoded_indices(slide, layer, desc.layer, desc.tile, indices);
    const auto& codebook = layer.entry->codebook;
    // Each value's codebook entry, in 8-bit units: its cell's entry, value k of the cell's 48.
    const auto entry_value = [&codebook](std::uint16_t index, std::size_t k) { return codebook ? codebook_value(*codebook, index, k) : 0.0; };
    const std::uint32_t across = Model::cells_across(length);
    for (std::size_t at = 0; at < rgb.size(); ++at) {
        const std::size_t p = at / RGB_BYTES, ch = at % RGB_BYTES, x = p % length, y = p / length;
        const std::size_t cell = (y / CELL_SIDE) * across + x / CELL_SIDE, k = ((y % CELL_SIDE) * CELL_SIDE + x % CELL_SIDE) * RGB_BYTES + ch;
        bytes[p * stride + (is_bgr ? RGB_BYTES - 1 - ch : ch)] = Model::drawn_value(rgb[at], static_cast<double>(corrections[at]), entry_value(indices[cell], k));
    }
#else
    static_cast<void>(slide); static_cast<void>(desc); static_cast<void>(info); static_cast<void>(pixels);
    throw std::logic_error("correct_tile in a build without ONNX Runtime, where read_correction is DECODED");
#endif
}
} // namespace IrisSlide
