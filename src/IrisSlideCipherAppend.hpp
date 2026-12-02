/**
 * @file IrisSlideCipherAppend.hpp
 * @brief A slide's codec cipher appended to it in place, and the version-2 index file the research
 * tools write (CipherStreamWriter_32.8).
 *
 * RTM Encode_18
 *
 * The encoder's last step before it seals a slide (decided 2026-12-02): the slide's network,
 * codebook and tiles' VQ indices appended as its CIPHER run. Internal to Iris-Slide; it can join the
 * public API when a caller outside the encoder needs to add a cipher. Until the encoder fits them
 * itself, the research tools write them as the version-2 index file, which IrisSlideCipher reads
 * (CipherMain.cpp).
 *
 * The Iris Slide Encoder is licensed under the MIT software license.
 */
#ifndef IrisSlideCipherAppend_hpp
#define IrisSlideCipherAppend_hpp
#include <cstdint>
#include <filesystem>
#include <span>
#include <vector>

#include "IrisFileExtension.hpp"
#include "IrisSlideTiles.hpp"

namespace IrisSlide {

// RTM Encode_18
/// The lanes append_cipher codes each tile's indices in unless told otherwise: four decode 3.5 to 4
/// times faster than one, for 8 bytes a lane (decided 2026-12-02).
constexpr std::uint8_t CIPHER_LANES_DEFAULT = 4;
/// What append_cipher writes, and where: one cipher entry serving `layers`, in the types get_cipher
/// hands back.
struct CipherAppendDesc {
    std::filesystem::path   slide;            ///< the slide the cipher is appended to, in place
    Cipher::Layers          layers   {};      ///< the layers the entry serves, from the lowest resolution; at least one
    Cipher::OnnxModel       model    {};      ///< the model the layers run; required
    /// The codebook a cell's index names an entry of; none when its role is undefined. Two entries at
    /// least, entry 0 all zero, `stored` holding entries x values values of `dtype`.
    Cipher::Codebook        codebook {};
    /// With a codebook: each tile of the entry's layers, in tile offsets order, its cells' indices
    /// row-major, (tile length / 4) squared of them; an empty span omits the tile's stream, which then
    /// reads as entry 0 throughout.
    std::span<const std::span<const std::uint16_t>> tile_indices;
    std::uint8_t            lanes = CIPHER_LANES_DEFAULT;   ///< the lanes each tile's indices are coded in, 1 to 255
};
/// Where append_cipher put the cipher.
struct CipherAppendInfo {
    std::uint64_t at           = 0;   ///< the CIPHER block's byte offset, the slide's length before
    std::uint64_t run_size     = 0;   ///< the run, CIPHER to the stream offsets: FILE_SUMMARY's CIPHER_RUN_SIZE
    std::uint64_t total        = 0;   ///< the run and the tiles' streams: what the slide grew by
    std::uint32_t stored_tiles = 0;   ///< the tiles whose index streams were written
    std::uint8_t  precision    = 0;   ///< the entropy table's probability bits; 0 with no codebook
};
/// Appends @p desc's cipher to the slide @p desc names, in place and without a re-encode, and where it
/// went into @p info: IFE lays the CIPHER run down after the slide's last byte, each tile's indices
/// coded by Iris-Slide's rANS coder against one table counted over every index; FILE_SIZE grows,
/// FILE_REVISION counts up, FILE_SUMMARY's CIPHER_RUN pair is set when the slide has one, and the tile
/// table's CIPHER_OFFSET is written last, the write that makes the cipher the slide's. The slide is
/// validated and read back before the call returns. Iris-Slide makes no copy: a caller who wants the
/// slide unchanged copies it first. Refused with SlideError::ENCODER_FAILED, naming the field and
/// leaving the slide as it was: a slide that is not valid, below IFE 1.1, whose FILE_SIZE is not its
/// length or that already carries a cipher; layers past the pyramid; no model, or a contract IFE does
/// not define; a codebook of fewer than two entries, whose stored bytes are not entries x values of its
/// type or whose entry 0 is not zero; indices without a codebook, for other than the layers' tiles,
/// with other than a tile's cells or past the codebook; a slide that cannot be written or does not read
/// back as written. A failure leaves @p info unchanged. Not safe beside a reader of the same slide.
[[nodiscard]] Iris::Result append_cipher (const CipherAppendDesc& desc, CipherAppendInfo& info) noexcept;

/// The version-2 index file, read and checked against the slide it is for: MAGIC "IRVQ", VERSION u16
/// (2), LAYER u16, K u32, D u16 (48), DTYPE u16 (1 int8, 2 fp16), SCALE f32, TILES u32 (the layer's
/// tiles), CELLS u32 (the indices a stored tile holds); the codebook, K x D values, entry 0 all zero;
/// OFFSETS u64 x TILES, each tile's indices' byte offset, 0 for none; each stored tile's CELLS u16
/// indices, row-major over its cells.
struct IndexFile {
    std::uint32_t                         layer = 0;
    Iris::File::constants::CodebookDtypes dtype = Iris::File::constants::CodebookDtypes::CODEBOOK_DTYPE_UNDEFINED;
    std::uint32_t                         entries = 0;
    std::uint16_t                         values  = 0;
    float                                 scale   = 0.f;
    std::vector<std::uint8_t>             codebook;   ///< K x D values, as stored
    std::vector<std::vector<std::uint16_t>> tiles;    ///< each tile of the layer's indices; empty for none
};

/// Reads @p path for the slide @p file describes. Throws std::invalid_argument naming the field and
/// its value for a file that is short, of another magic or version, for another layer or tile
/// count, whose codebook is not of 48 values an entry or whose entry 0 is not zero, whose scale is
/// not finite and above 0, whose offsets lie outside it, or whose indices lie past its codebook.
IndexFile read_index_file(const std::filesystem::path& path, const Iris::File::Abstraction::File& file);

}  // namespace IrisSlide
#endif /* IrisSlideCipherAppend_hpp */
