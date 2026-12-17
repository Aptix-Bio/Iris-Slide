// Copyright (c) 2026 Aptix Bio
//
//
//  IrisSlideJpegFrames.hpp
//  Iris
//
//  One JPEG decoder and one JPEG encoder for the whole library, by libjpeg-turbo: source frames (DICOM
//  1.2.840.10008.1.2.4.50, .51, .70) for the encoder, and JPEG tiles and associated images for the
//  reader, so both refuse a stream on the same terms; and the encoder's JPEG tiles. Its source is the
//  one translation unit that includes libjpeg-turbo's headers (OneUnitAbi_45.33), so these functions
//  take and give the library's own types alone.
//
#ifndef IrisSlideJpegFrames_hpp
#define IrisSlideJpegFrames_hpp
#include <cstdint>
#include <optional>
#include <span>

#include "IrisTypes.hpp"
#include "IrisBuffer.hpp"
#include "IrisSlideTypes.hpp"
#include "IrisSlideEncode.hpp"   // Quality and Subsampling
#include "IrisSlideGeometry.hpp"
#include "IrisSlideSourceCodec.hpp"

namespace IrisSlide {
// RTM Dicom_05
/// Decode one 8-bit JPEG stream into @p pixels, interleaved in @p format (RGB, BGR, RGBA or BGRA;
/// alpha is opaque). The size is read from the stream's own header and must equal @p expected;
/// @p pixels must hold exactly columns × rows × the format's bytes. Throws std::runtime_error
/// naming both sizes on a mismatch, the format when it is not one of the four, the precision when it
/// is not 8 bits, the color space the stream stores when @p stored is given and differs, and
/// libjpeg-turbo's message when the stream is malformed or truncated (a warning
/// is an error, TJPARAM_STOPONWARNING).
void decode_jpeg (std::span<const std::uint8_t> stream, FrameShape expected, Iris::Format format,
                  std::span<std::uint8_t> pixels, std::optional<FrameColor> stored = std::nullopt);

/// @p pixels, @p width x @p height interleaved in @p format (RGB, BGR, RGBA or BGRA), compressed as one baseline
/// JPEG stream at @p quality with @p subsampling's chroma, into a buffer of the stream's size. Throws
/// std::runtime_error naming the format or subsampling it does not take, @p pixels shorter than the image, or
/// libjpeg-turbo's message when it refuses.
Iris::Buffer encode_jpeg (std::span<const std::uint8_t> pixels, Iris::Format format, Quality quality, Subsampling subsampling,
                          std::uint32_t width, std::uint32_t height);

/// A source frame: decode_jpeg into interleaved 8-bit RGB, its stored color checked against the
/// instance's PhotometricInterpretation (@p stored).
void decode_jpeg_frame (std::span<const std::uint8_t> stream, FrameColor stored, FrameShape expected,
                        std::span<std::uint8_t> rgb);
} // END IRIS SLIDE NAMESPACE
#endif /* IrisSlideJpegFrames_hpp */
