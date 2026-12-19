// Copyright (c) 2026 Aptix Bio
//
/**
 * @file IrisSlideTiles.hpp
 * @brief Reading one slide tile: what to read, what the read wrote, and the calls; and the streams a
 * slide carries beside its tiles, its cipher and its clinical stream. A call named `read_*` decodes;
 * one named `get_*` hands back what the file stores, its stream still encoded.
 *
 * The terms are the Iris File Extension specification's (Definitions, Terms): a slide tile is a
 * square whose edge is the tile length (TILE_TABLE.TILE_LENGTH, one for the whole slide), layer 0
 * is the lowest resolution, a tile of a Z-stacked layer carries up to the layer's Z_PLANES focal
 * planes, its own count in its tile frame, and a NULL_TILE entry is a tile that is not encoded.
 * A focal plane is numbered by the AV1 stream's shown frames, in decode order; the specification
 * leaves how they map to focal depth open, and Iris-Slide's encoder writes them in Z order (its
 * ARCHITECTURE Q24).
 */
#ifndef IrisSlideTiles_hpp
#define IrisSlideTiles_hpp
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "IrisFileTypes.hpp"
#include "IrisSlideTypes.hpp"
#include "IrisTypes.hpp"
// The cipher enumerations (ModelContracts, CodebookRoles, CodebookDtypes, CipherStreams), generated
// from the Iris File Extension specification.
#include "IFE_Blocks.hpp"

namespace IrisSlide {
// RTM Api_04, Decode_08
/// The focal plane Iris-Slide shows when the caller names none. Today it is the middle plane; a
/// better choice changes no caller, and TileReadInfo::z_plane says which plane was read.
constexpr std::uint16_t Z_PLANE_SHOWN = 0xFFFF;
/// The greatest tile length read: a file declaring more is refused before anything is allocated
/// (TILE_LENGTH is 16-bit, and a tile of 65535 RGBA pixels square would be 16 GiB).
constexpr std::uint32_t TILE_LENGTH_MAX = 4096;

// RTM Api_04, Api_08
/// Which of a tile's forms a read returns. A slide may carry a cipher for a layer: a model and a
/// codebook that bring each decoded tile back toward the scanner's lossless original (docs/slide_model.md).
enum class TileCorrection : std::uint8_t {
    CIPHER,    ///< corrected by the slide's model and its cells' codebook entries, run through ONNX Runtime
    DECODED,   ///< as its codec decodes it
};

/// Which tile to read, and how.
struct TileReadDesc {
    Slide         slide   = nullptr;
    std::uint32_t layer   = 0;                        ///< from the lowest resolution, layer 0
    std::uint32_t tile    = 0;                        ///< within the layer, row-major from the upper left
    std::uint16_t z_plane = Z_PLANE_SHOWN;            ///< the focal plane: the stream's shown frame, from 0
    Iris::Format  format  = Iris::FORMAT_R8G8B8A8;    ///< the pixels' layout: 8-bit RGB, BGR, RGBA or BGRA
    /// CIPHER, the default, returns the tile corrected wherever the slide carries a cipher for its layer
    /// and this build has ONNX Runtime, and as decoded elsewhere; DECODED returns it as decoded.
    TileCorrection correction = TileCorrection::CIPHER;
};

/// What a read of one tile writes; filled by the calls below.
struct TileReadInfo {
    std::uint32_t  length       = 0;                            ///< the tile length: pixels across and down
    std::size_t    bytes        = 0;                            ///< length x length pixels of format; 0 for a tile not encoded
    Iris::Format   format       = Iris::FORMAT_UNDEFINED;       ///< the pixels' layout, as asked
    Iris::Encoding encoding     = Iris::TILE_ENCODING_UNDEFINED; ///< the tile byte-stream's encoding
    std::uint16_t  z_plane      = 0;                            ///< the focal plane read (asked for, for a tile not encoded)
    std::uint16_t  z_planes     = 0;                            ///< the focal planes the tile carries; 0 for a tile not encoded
    float          scale        = 0.f;                          ///< the layer's SCALE as the file records it
    std::uint64_t  global_index = 0;                            ///< the global tile index
    TileCorrection correction   = TileCorrection::DECODED;      ///< which form the read returns, CIPHER only where it applied the cipher
    /// RTM Phantom_06: false for a remote slide's tile its cache does not hold yet (D13): nothing was
    /// read, bytes and z_planes are 0 as for a tile not encoded, and the tile is queued for fetching.
    bool           resident     = true;
    bool operator== (const TileReadInfo&) const = default;
};

// RTM Api_07
/// What get_tile hands back: the tile's stream as the file stores it, and what TileReadInfo says of
/// the same tile. @p stream is weak and read-only: it wraps the bytes in place in the slide's mapping
/// of the file, copied nowhere, valid while the slide is open (while any copy of its Slide lives),
/// and a write through it faults on the read-only mapping. Nothing is decoded, so there is no pixel
/// layout or focal plane read: an AV1 tile's focal planes are all in its one stream.
struct TileGetInfo {
    Iris::Buffer   stream       = nullptr;                      ///< weak over the mapped bytes; empty for a tile not encoded
    std::uint32_t  length       = 0;                            ///< the tile length: pixels across and down
    std::size_t    bytes        = 0;                            ///< the stream's length; 0 for a tile not encoded
    Iris::Encoding encoding     = Iris::TILE_ENCODING_UNDEFINED; ///< the tile byte-stream's encoding
    std::uint16_t  z_planes     = 0;                            ///< the focal planes the stream carries; 0 for a tile not encoded
    float          scale        = 0.f;                          ///< the layer's SCALE as the file records it
    std::uint64_t  global_index = 0;                            ///< the global tile index
    bool           resident     = true;                         ///< as TileReadInfo::resident: false, no stream yet and the tile queued
};

/// What read_tile would write for @p desc, into @p info, with nothing decoded, so a caller can size
/// its buffer first. Fails as read_tile does for a tile the slide does not have, a focal plane the
/// tile does not carry, a format not listed, or a tile length above TILE_LENGTH_MAX.
[[nodiscard]] IRIS_EXPORT Iris::Result get_tile_read_info (const TileReadDesc& desc, TileReadInfo& info) noexcept;

/// Decodes the tile @p desc names into @p pixels and says what it wrote in @p info. A @p pixels
/// that holds a buffer is filled and its size set, and one whose capacity is below info.bytes is
/// refused naming both; an empty @p pixels receives a new buffer. A tile that is not encoded
/// (NULL_TILE) is a success with z_planes and bytes 0 and @p pixels empty, and so is a remote slide's
/// tile its cache does not hold yet, with info.resident false and the tile queued for fetching
/// (IrisSlideRemote.hpp). A failure Iris-Slide
/// finds is SlideError::TILE_UNREADABLE; one the Iris File Extension reports keeps its domain and
/// code. On failure @p pixels' contents are undefined. Safe on any thread.
/// Where @p desc asks for TileCorrection::CIPHER, the default, and the slide carries a model for the
/// layer that ONNX Runtime loaded, the tile is returned corrected by the model and each cell's codebook
/// entry, as a viewer draws it, and info.correction is CIPHER; otherwise it is the tile as decoded and
/// info.correction is DECODED. A model run that fails fails the read with ONNX Runtime's message.
[[nodiscard]] IRIS_EXPORT Iris::Result read_tile (const TileReadDesc& desc, Iris::Buffer& pixels, TileReadInfo& info) noexcept;

/// Hands back the tile @p desc names as the file stores it, still encoded, into @p info, with
/// nothing decoded or copied (TileGetInfo). Reads @p desc's slide, layer and tile; its format and
/// focal plane are not read, so one desc serves this call and read_tile. A tile that is not encoded
/// (NULL_TILE) is a success with no stream, no bytes and no focal planes, and so is a remote slide's
/// tile its cache does not hold yet, with info.resident false and the tile queued for fetching
/// (IrisSlideRemote.hpp). A layer or tile the slide
/// does not have, a tile length above TILE_LENGTH_MAX, and a frame recording several focal planes
/// under an encoding that carries one are refused with the errors read_tile gives for them. A failure
/// leaves @p info unchanged. Safe on any thread.
[[nodiscard]] IRIS_EXPORT Iris::Result get_tile (const TileReadDesc& desc, TileGetInfo& info) noexcept;
// RTM Api_08
namespace Cipher {
/// The edge in pixels of the cell one VQ index covers, and that MODEL_CONTRACT_RGB_CORRECTIONS
/// corrects as 48 values: a tile of length L has (L / CELL_SIDE) squared indices.
constexpr std::uint32_t CELL_SIDE = 4;
/// The layers a slide's cipher entry serves: `number` of them from `start`, layer 0 the lowest
/// resolution; a number of 0 serves none.
struct Layers {
    std::uint32_t start  = 0;
    std::uint32_t number = 0;
    bool operator== (const Layers&) const = default;
};
/// An ONNX model as the slide stores it: its serialized ModelProto (the ONNX protobuf), which a
/// runtime takes as bytes and a length, and the contract its tensors follow. `serialized` is weak
/// and read-only, valid while the slide is open; empty, with the contract undefined, for none.
struct OnnxModel {
    Iris::File::constants::ModelContracts contract   = Iris::File::constants::ModelContracts::MODEL_CONTRACT_UNDEFINED;
    Iris::Buffer                          serialized = nullptr;
};
/// A VQ codebook as the slide stores it: `entries` entries of `values` values each, entry 0 all
/// zero, every value of type `dtype` and, times `multiplier`, a correction in 8-bit units, applied as
/// `role` says. `stored` holds the entries one after another, weak and read-only, valid while the
/// slide is open; empty, with the role undefined, for none.
struct Codebook {
    Iris::File::constants::CodebookRoles  role       = Iris::File::constants::CodebookRoles::CODEBOOK_ROLE_UNDEFINED;
    std::uint32_t                         entries    = 0;
    std::uint16_t                         values     = 0;   ///< 48 under MODEL_CONTRACT_RGB_CORRECTIONS
    Iris::File::constants::CodebookDtypes dtype      = Iris::File::constants::CodebookDtypes::CODEBOOK_DTYPE_UNDEFINED;
    float                                 multiplier = 0.f;
    Iris::Buffer                          stored     = nullptr;
};
} // namespace Cipher
/// Which layer's cipher to get: the model, codebook and tile streams a slide carries for its tiles
/// beyond their encoded streams.
struct CipherGetDesc {
    Slide         slide = nullptr;
    std::uint32_t layer = 0;                  ///< from the lowest resolution, layer 0
};
/// What get_cipher hands back for the layer: the entry serving it, the layers it serves and its
/// slots. A slot the slide leaves empty is empty here, and so is every slot after it: a codebook is
/// carried only with a model, and tile streams only with a codebook.
struct CipherGetInfo {
    Cipher::Layers                        layers       {};   ///< none when no entry serves the layer
    Cipher::OnnxModel                     model        {};
    Cipher::Codebook                      codebook     {};
    Iris::File::constants::CipherStreams  tile_streams = Iris::File::constants::CipherStreams::CIPHER_STREAM_UNDEFINED; ///< what read_tile_indices reads
    /// Why ONNX Runtime refused the layer's model when the slide opened, so read_tile returns its
    /// tiles as decoded; empty when it was loaded, when there is no model, or in a build without
    /// ONNX Runtime. Valid while the slide is open.
    std::string_view                      model_refusal {};
};
/// What read_tile_indices wrote.
struct TileIndicesInfo {
    std::uint32_t cells  = 0;                 ///< (tile length / 4) squared indices written, row-major over the tile's 4 x 4 cells
    bool          stored = false;             ///< false: the tile carries no indices and every one written is 0
};
/// Hands back the cipher entry serving @p desc's layer, as stored, into @p info. A slide or layer
/// with none is a success with every field empty, so the tiles are drawn as decoded. A slide whose
/// cipher cannot be read is refused with IFE's Result, as IFE returned it, when IFE refused it, and
/// otherwise with SlideError::SLIDE_INFO_UNREADABLE naming the field and its value; its tiles still read. A failure leaves @p info unchanged. Safe on any thread.
[[nodiscard]] IRIS_EXPORT Iris::Result get_cipher (const CipherGetDesc& desc, CipherGetInfo& info) noexcept;
/// Writes the VQ index of each 4 x 4 cell of the tile @p desc names into the first info.cells entries
/// of @p indices, and what it wrote into @p info; a tile with none writes zeros, entry 0. It reads
/// @p desc's slide, layer and tile; its format and focal plane are not read, so one desc serves this
/// call and read_tile. A span shorter than the tile's cells is refused naming both; a tile length
/// that is not a multiple of 4, a tile the slide does not have, an index past the codebook or
/// indices that cannot be decoded are SlideError::TILE_UNREADABLE; lanes IFE refuses to slice are
/// IFE's Result, as IFE returned it. Safe on any thread.
[[nodiscard]] IRIS_EXPORT Iris::Result read_tile_indices (const TileReadDesc& desc, std::span<std::uint16_t> indices,
                                                          TileIndicesInfo& info) noexcept;
// RTM Api_10
/// What get_clinical_stream hands back: the slide's clinical stream (IFE's CLINICAL_METADATA: the
/// patient, the request and its interpretation) as the file stores it, and the serialization the
/// file declares for it. @p stream is weak and read-only over the slide's mapping, valid while the
/// slide is open; empty, with the encoding undefined, for a slide that carries none.
struct ClinicalStreamInfo {
    Iris::File::constants::ClinicalEncodings encoding = Iris::File::constants::ClinicalEncodings::CLINICAL_UNDEFINED;
    Iris::Buffer                             stream   = nullptr;
};
/// Hands back @p slide's clinical stream, unparsed and uncopied, into @p info. A slide with none is a
/// success with no stream and CLINICAL_UNDEFINED. No slide, or a stream whose encoding IFE does not
/// define, is SlideError::SLIDE_INFO_UNREADABLE naming the value; a slide whose stream runs past
/// the file's end is refused by open_slide. A failure leaves @p info unchanged. Safe on any thread.
[[nodiscard]] IRIS_EXPORT Iris::Result get_clinical_stream (const Slide& slide, ClinicalStreamInfo& info) noexcept;
} // namespace IrisSlide
#endif /* IrisSlideTiles_hpp */
