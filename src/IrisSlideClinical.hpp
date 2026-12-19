// Copyright (c) 2026 Aptix Bio
//
/**
 * @file IrisSlideClinical.hpp
 * @brief A clinical stream appended to a slide already written (ClinicalStreamAppend_6.9).
 *
 * RTM Identity_04
 *
 * Decided 2026-11-30 (Q6): the clinical stream (IFE's CLINICAL_METADATA: the patient, the request
 * and its interpretation) is the caller's bytes, written verbatim with the `clinical_encodings`
 * value the caller names. Iris-Slide makes no HL7 or FHIR of its own from a source's DICOM patient
 * module; that mapping belongs to the tool that owns it. A slide already written takes its stream
 * here, in place and without a re-encode: the stream is appended as one CLINICAL_METADATA block,
 * FILE_SIZE grown, FILE_REVISION counted up and METADATA.CLINICAL_OFFSET pointed at the block
 * last, and the slide is validated before the call returns. Iris-Slide makes no copy (decided
 * 2026-11-30): a caller who wants the slide unchanged copies it first. The
 * encoding is IFE's own enumeration, with no copy of it in Iris-Headers (decided
 * 2026-11-30); a reader finds the stream through IFE's lifted file.
 *
 * The Iris Slide Encoder is licensed under the MIT software license.
 */
#pragma once

#include <filesystem>
#include <string>

#include "IrisFileExtension.hpp"

namespace IrisSlide {

/// What `append_clinical_stream` writes, and where.
struct ClinicalAppendDesc {
    /// The slide the stream is appended to, in place.
    std::filesystem::path   slide;
    /// The stream's serialization, as the file declares it to a reader: IFE's own clinical_encodings.
    Iris::File::constants::ClinicalEncodings encoding = Iris::File::constants::ClinicalEncodings::CLINICAL_UNDEFINED;
    /// The stream, written byte for byte.
    std::string             stream;
};

/// Appends @p desc.stream to @p desc.slide as its clinical stream. Throws std::invalid_argument,
/// before anything is written, for an empty stream, an encoding IFE does not define, a slide
/// below IFE 1.1 (whose METADATA has no CLINICAL_OFFSET), one whose FILE_SIZE is not its length,
/// or one that already carries a clinical stream; std::runtime_error, after putting the slide back
/// as it was, when it cannot be written or does not validate.
void append_clinical_stream(const ClinicalAppendDesc& desc);

}  // namespace IrisSlide
