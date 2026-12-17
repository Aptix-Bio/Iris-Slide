// Copyright (c) 2026 Aptix Bio
//
/**
 * @file IrisSlideIndexFile.hpp
 * @brief The version-2 index file a research tool writes: a codebook and each tile's VQ indices, read
 * for IrisSlideCipher's append (CipherStreamWriter_32.8).
 *
 * RTM Encode_18
 *
 * Internal to Iris-Slide: the command line (CipherMain.cpp) reads it and hands its contents to the
 * public append_cipher (IrisSlideCipherAppend.hpp), which a caller with indices in hand calls
 * directly. Defined in IrisSlideCipherAppend.cpp, beside append_cipher, whose value sizes it shares.
 *
 * The Iris Slide Encoder is licensed under the MIT software license.
 */
#ifndef IrisSlideIndexFile_hpp
#define IrisSlideIndexFile_hpp
#include <cstdint>
#include <filesystem>
#include <vector>

#include "IrisFileExtension.hpp"

namespace IrisSlide {

/// The version-2 index file, read and checked against the slide it is for: MAGIC "IRVQ", VERSION u16
/// (2), LAYER u16, K u32, D u16 (48), DTYPE u16 (1 int8, 2 fp16), MULTIPLIER f32, TILES u32 (the layer's
/// tiles), CELLS u32 (the indices a stored tile holds); the codebook, K x D values, entry 0 all zero;
/// OFFSETS u64 x TILES, each tile's indices' byte offset, 0 for none; each stored tile's CELLS u16
/// indices, row-major over its cells.
struct IndexFile {
    std::uint32_t                         layer = 0;
    Iris::File::constants::CodebookDtypes dtype = Iris::File::constants::CodebookDtypes::CODEBOOK_DTYPE_UNDEFINED;
    std::uint32_t                         entries    = 0;
    std::uint16_t                         values     = 0;
    float                                 multiplier = 0.f;
    std::vector<std::uint8_t>             codebook;   ///< K x D values, as stored
    std::vector<std::vector<std::uint16_t>> tiles;    ///< each tile of the layer's indices; empty for none
};

/// Reads @p path for the slide @p file describes. Throws std::invalid_argument naming the field and
/// its value for a file that is short, of another magic or version, for another layer or tile
/// count, whose codebook is not of 48 values an entry or whose entry 0 is not zero, whose multiplier is
/// not finite and above 0, whose offsets lie outside it, or whose indices lie past its codebook.
IndexFile read_index_file(const std::filesystem::path& path, const Iris::File::Abstraction::File& file);

}  // namespace IrisSlide
#endif /* IrisSlideIndexFile_hpp */
