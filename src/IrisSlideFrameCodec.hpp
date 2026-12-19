// Copyright (c) 2026 Aptix Bio
//
//
//  IrisSlideFrameCodec.hpp
//  Iris
//
//  The one funnel from a source frame's compressed bytes to its pixels: a source module reads the
//  bytes, decode_frame decodes them by the codec they declare. A codec is one case here and one
//  module behind it (JPEG 2000 and HTJ2K: IrisSlideOpenJpeg; JPEG: IrisSlideJpegFrames).
//
#ifndef IrisSlideFrameCodec_hpp
#define IrisSlideFrameCodec_hpp
#include <cstdint>
#include <span>

#include "IrisSlideOpenJpeg.hpp"
#include "IrisSlideSourceCodec.hpp"
#include "IrisTypes.hpp"

namespace IrisSlide {
// RTM Dicom_05
/// Decode one frame of @p codec into @p rgb, interleaved RGB8 of @p shape (sized from the
/// codestream's own header and compared with @p shape). Throws std::runtime_error naming the codec
/// when it is not one this build decodes, and the codec module's refusal otherwise.
void decode_frame (SourceCodec codec, FrameColor color, std::span<const std::uint8_t> bytes, FrameShape shape,
                   std::span<std::uint8_t> rgb);
#if IRIS_SLIDE_IRIS_HTJ2K
// RTM Decode_15
/// Decode one HTJ2K frame whose color transform is on (a YCbCr photometric) through Iris-HTJ2K's
/// Iris::SIMD codec into @p rgb, interleaved RGB8 of @p shape. Fails, naming the value, where the
/// codestream's own size differs from @p shape or the frame uses a part of HTJ2K Iris-HTJ2K does not
/// decode; decode_frame then decodes it through OpenJPEG (FramesThroughSimd_46.3).
[[nodiscard]] Iris::Result decode_htj2k_frame (std::span<const std::uint8_t> codestream, FrameShape shape,
                                               std::span<std::uint8_t> rgb) noexcept;
#endif
} // END IRIS SLIDE NAMESPACE
#endif /* IrisSlideFrameCodec_hpp */
