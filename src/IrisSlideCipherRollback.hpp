// Copyright (c) 2026 Aptix Bio
//
/**
 * @file IrisSlideCipherRollback.hpp
 * @brief What an append records of a slide before it writes, and the rollback that puts the slide
 * back from it when the append fails (CipherAppendPublic_32.14).
 *
 * RTM Encode_18
 *
 * Internal to append_cipher (IrisSlideCipherAppend.cpp), declared here so a test reaches the rollback
 * directly: its refusals name the path and the step that failed.
 *
 * The Iris Slide Encoder is licensed under the MIT software license.
 */
#ifndef IrisSlideCipherRollback_hpp
#define IrisSlideCipherRollback_hpp
#include <cstdint>
#include <filesystem>
#include <string>

#include "IrisFileExtension.hpp"

namespace IrisSlide {

/// What the slide's own blocks record, read from its mapping, so a failed append can put it back.
struct SlideFields {
    std::uint64_t        file_size  = 0;
    std::uint32_t        version    = 0;   // major << 16 | minor
    std::uint16_t        major      = 0, minor = 0;
    std::uint32_t        revision   = 0;
    Iris::File::Offset   tile_table = Iris::File::constants::NULL_OFFSET;
    Iris::File::Offset   summary    = Iris::File::constants::NULL_OFFSET;
    Iris::File::Offset   cipher     = Iris::File::constants::NULL_OFFSET;
    Iris::File::Offset   run_offset = Iris::File::constants::NULL_OFFSET;
    std::uint64_t        run_size   = 0;
};

/// The slide's header, FILE_SUMMARY's CIPHER_RUN pair and the tile table's CIPHER_OFFSET put back as
/// @p fields recorded them, and its appended bytes cut off, so a failed append leaves the slide as it
/// found it. Called after the mapping is closed, which Windows needs before the file is resized.
/// Returns why the slide could not be put back, naming the path and the step, or an empty string.
std::string put_back (const std::filesystem::path& path, const SlideFields& fields) noexcept;

} // namespace IrisSlide
#endif /* IrisSlideCipherRollback_hpp */
