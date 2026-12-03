// RTM Api_08
//
// A slide's cipher as get_cipher and read_tile_indices hand it out: the ONNX model, the VQ codebook
// and each tile's VQ indices, read from the slide's own CIPHER block through IFE's Parser
// (`cipher_entry`, `cipher_lanes`). When the slide opens, each layer's entry is looked up once and,
// for an entry whose streams are VQ indices, the rANS table of its ENTROPY_TABLES row 0 is built
// once and shared by the layers the entry serves; a tile's indices are then decoded on each read.
// A cipher that cannot be read leaves the slide open, its tiles read as decoded, and every cipher
// call refuses naming the field and its value.
#ifndef IrisSlideCipher_hpp
#define IrisSlideCipher_hpp
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "IrisFileExtension.hpp"
#include "IrisSlideRans.hpp"

namespace IrisSlide {
/// One layer's cipher entry, as the slide's Parser hands it out.
struct LayerCipher {
    /// The entry serving the layer; none when no entry does. Its spans point into the slide's
    /// mapping, valid while the slide is open.
    std::optional<Iris::File::CipherEntryView> entry;
    /// The table the entry's VQ index streams decode against; null when it has none.
    std::shared_ptr<const RansTable>           table;
};

/// A slide's cipher, read when the slide opens.
struct SlideCipher {
    std::optional<Iris::Result> refusal;   ///< why the cipher could not be read, IFE's Result as IFE returned it; the calls refuse with it
    std::vector<LayerCipher>   layers;    ///< one a layer of the slide
};

/// Reads the cipher of the slide @p parser maps and @p file describes; never throws, since a slide
/// opens without one: a cipher that cannot be read is recorded in the result's refusal.
SlideCipher read_slide_cipher (const Iris::File::Parser& parser, const Iris::File::Abstraction::File& file) noexcept;
} // namespace IrisSlide
#endif /* IrisSlideCipher_hpp */
