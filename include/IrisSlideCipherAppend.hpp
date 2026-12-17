// Copyright (c) 2026 Aptix Bio
//
/**
 * @file IrisSlideCipherAppend.hpp
 * @brief A slide's cipher appended to it in place: its ONNX model, its codebook and its tiles' VQ
 * indices, as the slide's CIPHER run (CipherStreamWriter_32.8, CipherAppendPublic_32.14).
 *
 * RTM Encode_18, Api_09
 *
 * A caller's call for a slide already written, public since 2026-12-02 (D43): a model trained
 * elsewhere, or a test's cipher on a copy of a slide. The encoder lays its own cipher down with its
 * Builder before the tile table, and calls none of this (ARCHITECTURE D33, amended 2026-12-03). The types are get_cipher's
 * (IrisSlideTiles.hpp), so what is appended reads back in the same terms. The full reference is
 * docs/slide_model.md.
 */
#ifndef IrisSlideCipherAppend_hpp
#define IrisSlideCipherAppend_hpp
#include <cstdint>
#include <filesystem>
#include <span>

#include "IrisSlideTiles.hpp"

namespace IrisSlide {

// RTM Encode_18, Api_09
/// The lanes append_cipher codes each tile's indices in unless told otherwise: four decode 3.5 to 4
/// times faster than one, for 8 bytes a lane (D32).
constexpr std::uint8_t CIPHER_LANES_DEFAULT = 4;

/// One tile's indices already coded by Iris-Slide's rANS coder: each lane's run of bytes, the form
/// in which the Iris File Extension's Builder takes a tile's cipher stream; no lanes for a tile whose
/// stream is omitted.
using CipherTileLanes = std::span<const std::span<const std::uint8_t>>;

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
    /// With a codebook, in place of `tile_indices`: each tile's indices already coded, as the encoder
    /// codes them while it compresses the tile (D34), against the table `frequencies` (ENTROPY_TABLES
    /// row 0, one a codebook entry) at `precision` bits.
    std::span<const CipherTileLanes> tile_lanes;
    std::span<const std::uint16_t>   frequencies;
    std::uint8_t                     precision = 0;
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
/// slide unchanged copies it first. A slide the Iris File Extension cannot map, validate or read is
/// refused with IFE's own Result (D12). Refused with SlideError::ENCODER_FAILED, naming the field and
/// leaving the slide as it was: a slide below IFE 1.1, whose FILE_SIZE is not its length or that
/// already carries a cipher; layers past the pyramid; no model, or a contract IFE does not define; a
/// codebook of fewer than two entries, whose stored bytes are not entries x values of its type or
/// whose entry 0 is not zero; indices without a codebook, for other than the layers' tiles, with other
/// than a tile's cells or past the codebook; coded tiles beside indices, for other than the layers'
/// tiles, or with a table that is not one entry's frequency each summing to 2^precision; a slide that
/// cannot be written or does not read back as written. A rule of the specification that IFE's Builder
/// holds and Iris-Slide does not check first, a MULTIPLIER other than 1.0 under a DTYPE other than
/// CODEBOOK_INT8 among them, is refused with IFE's own Result (D12), the slide left as it was. A
/// failure leaves @p info unchanged. Not safe
/// beside a reader or another writer of the same slide.
[[nodiscard]] IRIS_EXPORT Iris::Result append_cipher (const CipherAppendDesc& desc, CipherAppendInfo& info) noexcept;

} // namespace IrisSlide
#endif /* IrisSlideCipherAppend_hpp */
