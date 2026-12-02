// RTM Api_08
//
// A slide's augmentation as get_augmentation and read_tile_indices hand it out: the ONNX model, the
// VQ codebook and each tile's VQ indices. Until the slide's CIPHER block carries them, they are read
// when the slide opens from two files beside it, which the calls' contract hides, so an engine reads
// them now as it will read them from the file:
//
//   `<slide>.onnx`  the model's bytes, serving the slide's highest-resolution layer;
//   `<slide>.bin`   version 2, little-endian: MAGIC "IRVQ", VERSION u16 (2), LAYER u16, K u32,
//                   D u16 (48), DTYPE u16 (1 int8, 2 fp16), SCALE f32, TILES u32 (the layer's
//                   tiles), CELLS u32 (the indices a stored tile holds); the codebook, K x D values,
//                   entry 0 all zero; OFFSETS u64 x TILES, each tile's indices' byte offset, 0 for a
//                   tile with none; each stored tile's CELLS u16 indices, row-major over its cells.
//
// Neither file is part of the Iris File Extension. A file that cannot be read leaves the slide open,
// its tiles read as decoded, and every augmentation call refuses naming the field and its value.
#ifndef IrisSlideAugmentation_hpp
#define IrisSlideAugmentation_hpp
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>
#include "IrisFileExtension.hpp"

namespace IrisSlide {
/// The model contract the `.onnx` file's model meets: RGB in, RGB corrections out, in 0..1.
constexpr std::uint16_t SIDECAR_MODEL_CONTRACT = 1;

/// What the files beside a slide hold, checked when the slide opens.
struct Augmentation {
    std::optional<std::string>  refusal;        ///< why the files could not be read; the calls refuse with it
    std::uint32_t               layer = 0;      ///< the layer the model and the indices serve
    std::vector<std::byte>      model;          ///< the `.onnx` file's bytes; empty: no model
    std::uint32_t               entries = 0;    ///< the codebook's K; 0: no codebook
    std::uint16_t               values = 0;
    std::uint16_t               dtype = 0;
    float                       scale = 0.f;
    std::uint32_t               cells = 0;      ///< the indices a stored tile holds
    std::vector<std::byte>      codebook;       ///< K x D values
    std::vector<std::uint64_t>  offsets;        ///< each tile's indices in index_file, 0 for none
    std::vector<std::byte>      index_file;     ///< the `.bin` file's bytes
};

/// Reads the files beside @p slide_path for the slide @p file describes; never throws, since a
/// slide opens without them: a file that cannot be read is recorded in the result's refusal.
Augmentation read_augmentation (const std::filesystem::path& slide_path, const Iris::File::Abstraction::File& file) noexcept;
} // namespace IrisSlide
#endif /* IrisSlideAugmentation_hpp */
