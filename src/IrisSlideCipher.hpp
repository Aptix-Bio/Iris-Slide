// Copyright (c) 2026 Aptix Bio
//
// RTM Api_08
//
// A slide's cipher as get_cipher and read_tile_indices hand it out: the ONNX model, the VQ codebook
// and each tile's VQ indices, read from the slide's own CIPHER block through IFE's Parser
// (`cipher_entry`, `cipher_lanes`). When the slide opens, each layer's entry is looked up once and,
// for an entry whose streams are VQ indices, the rANS table of its ENTROPY_TABLES row 0 is built
// once and shared by the layers the entry serves; a tile's indices are then decoded on each read.
// A cipher that cannot be read leaves the slide open, its tiles read as decoded, and every cipher
// call refuses naming the field and its value. In a build with ONNX Runtime (IRIS_SLIDE_ONNX_RUNTIME)
// each entry's model is also loaded into a session when the slide opens, shared by the layers the
// entry serves, and read_tile corrects each tile with it and its cells' codebook entries
// (correct_tile; ReadTileCorrected_37.3, amended 2026-12-06); a model ONNX Runtime refuses leaves its layers
// read as decoded.
#ifndef IrisSlideCipher_hpp
#define IrisSlideCipher_hpp
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "IrisFileExtension.hpp"
#include "IrisSlideRans.hpp"
#include "IrisSlideTiles.hpp"   // TileReadDesc, TileReadInfo and TileCorrection, which read_tile takes and returns

namespace IrisSlide {
class OnnxModel;
class Slide_t;
/// One layer's cipher entry, as the slide's Parser hands it out.
struct LayerCipher {
    /// The entry serving the layer; none when no entry does. Its spans point into the slide's
    /// mapping, valid while the slide is open.
    std::optional<Iris::File::CipherEntryView> entry;
    /// The table the entry's VQ index streams decode against; null when it has none.
    std::shared_ptr<const RansTable>           table;
    /// The entry's model in an ONNX Runtime session; null in a build without ONNX Runtime, for an
    /// entry with no model, or for one ONNX Runtime refused.
    std::shared_ptr<const OnnxModel>           model;
    /// Why ONNX Runtime refused the entry's model; empty when it was loaded or there is none.
    std::string                                model_refusal;
};

/// A slide's cipher, read when the slide opens.
struct SlideCipher {
    std::optional<Iris::Result> refusal;   ///< why the cipher could not be read, IFE's Result as IFE returned it; the calls refuse with it
    std::vector<LayerCipher>   layers;    ///< one a layer of the slide
};

/// Reads the cipher of the slide @p parser maps and @p file describes; never throws, since a slide
/// opens without one: a cipher that cannot be read is recorded in the result's refusal.
SlideCipher read_slide_cipher (const Iris::File::Parser& parser, const Iris::File::Abstraction::File& file) noexcept;
/// Which form a read of @p desc returns: CIPHER where it asks for the corrected tile and @p slide's
/// cipher holds a model for its layer, DECODED otherwise.
TileCorrection read_correction (const Slide_t& slide, const TileReadDesc& desc) noexcept;
/// Value @p k of codebook entry @p index in 8-bit units, as a viewer applies it: an INT8 value times
/// the codebook's multiplier, an FP16 value as it is. The caller keeps @p index below k and @p k below d.
double codebook_value (const Iris::File::CipherEntryView::Codebook& codebook, std::uint16_t index, std::size_t k) noexcept;
/// Corrects @p pixels, the tile @p desc names as decoded into @p info's format, by the layer's model
/// and each cell's codebook entry: each value Model::drawn_value of its decoded value, its correction
/// and its entry (codebook_value), as a viewer adds them (docs/slide_model.md). Called where
/// read_correction is CIPHER; throws naming what failed, and a failure fails the read.
void correct_tile (const Slide_t& slide, const TileReadDesc& desc, const TileReadInfo& info, Buffer& pixels);
} // namespace IrisSlide
#endif /* IrisSlideCipher_hpp */
