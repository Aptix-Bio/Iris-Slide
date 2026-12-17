// Copyright (c) 2026 Aptix Bio
//
//
//  IrisSlideJpegFrames.cpp
//  Iris
//
//  libjpeg-turbo 3 (tj3 API); the handle is owned by a std::unique_ptr with tj3Destroy, so a
//  refusal thrown at any step releases it. The library's one translation unit that includes
//  libjpeg-turbo's headers (OneUnitAbi_45.33).
//
#include "IrisSlideJpegFrames.hpp"

#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include "IrisCore.hpp"   // Iris::Create_strong_buffer

#include <turbojpeg.h>

namespace IrisSlide {
namespace {
constexpr int SAMPLE_BITS = 8;
constexpr int STOP_ON_WARNING = 1;
constexpr int NO_REALLOCATION = 1;   // TJPARAM_NOREALLOC set: libjpeg-turbo writes only into the buffer it is given

[[noreturn]] void refuse (const std::string& what)
{
    throw std::runtime_error("JPEG stream refused: " + what);
}
/// The name of a color space libjpeg-turbo reports for a stream (TJPARAM_COLORSPACE).
std::string color_space_name (int space)
{
    if (space == TJCS_YCbCr) return "YCbCr";
    if (space == TJCS_RGB) return "RGB";
    return "color space " + std::to_string(space);
}
/// libjpeg-turbo's pixel layout and bytes per pixel for @p format; throws naming any other format.
std::pair<TJPF, std::size_t> layout_of (Iris::Format format)
{
    switch (format) {
        case Iris::FORMAT_R8G8B8:   return {TJPF_RGB, RGB_BYTES};
        case Iris::FORMAT_B8G8R8:   return {TJPF_BGR, RGB_BYTES};
        case Iris::FORMAT_R8G8B8A8: return {TJPF_RGBA, RGBA_BYTES};
        case Iris::FORMAT_B8G8R8A8: return {TJPF_BGRA, RGBA_BYTES};
        case Iris::FORMAT_UNDEFINED: break;
    }
    refuse("pixel format " + std::to_string(int(format)) + " is not RGB, BGR, RGBA or BGRA");
}
/// libjpeg-turbo's chroma subsampling for @p subsampling; throws naming any other value.
TJSAMP sampling_of (Subsampling subsampling)
{
    switch (subsampling) {
        case SUBSAMPLE_444: return TJSAMP_444;
        case SUBSAMPLE_422: return TJSAMP_422;
        case SUBSAMPLE_420: return TJSAMP_420;
    }
    throw std::runtime_error("JPEG tile not compressed: subsampling " + std::to_string(int(subsampling)) + " is not 4:4:4, 4:2:2 or 4:2:0");
}
} // namespace

Iris::Buffer encode_jpeg (std::span<const std::uint8_t> pixels, Iris::Format format, Quality quality, Subsampling subsampling,
                          std::uint32_t width, std::uint32_t height)
{
    // 1. The pixels' layout, and room for the largest stream libjpeg-turbo can write for this image (tj3JPEGBufSize).
    const auto [layout, pixel_bytes] = layout_of(format);
    if (pixels.size() < std::size_t{width} * height * pixel_bytes)
        throw std::runtime_error("JPEG tile not compressed: " + std::to_string(pixels.size()) + " bytes of pixels for a " + std::to_string(width) +
                                 " x " + std::to_string(height) + " image of " + std::to_string(pixel_bytes) + " bytes a pixel");
    const TJSAMP sampling = sampling_of(subsampling);
    Iris::Buffer stream = Iris::Create_strong_buffer(tj3JPEGBufSize(static_cast<int>(width), static_cast<int>(height), sampling));
    // 2. A compressor at the quality and subsampling asked for, released at scope exit whatever happens.
    std::unique_ptr<void, decltype(&tj3Destroy)> handle(tj3Init(TJINIT_COMPRESS), &tj3Destroy);
    if (!handle) throw std::runtime_error("JPEG tile not compressed: libjpeg-turbo made no compressor");
    const auto require = [&handle](int status, const std::string& step) {   // libjpeg-turbo's status, 0 for success
        if (status != 0) throw std::runtime_error("JPEG tile not compressed: " + step + ": " + tj3GetErrorStr(handle.get()));
    };
    require(tj3Set(handle.get(), TJPARAM_QUALITY, quality), "the quality");
    require(tj3Set(handle.get(), TJPARAM_SUBSAMP, sampling), "the subsampling");
    // The buffer is the Iris::Buffer's own, so libjpeg-turbo must never reallocate it: a block it grew would be
    // its own allocation, which the Iris::Buffer does not own and would leak. With reallocation off, a stream
    // that outgrew the buffer is a refusal naming libjpeg-turbo's error.
    require(tj3Set(handle.get(), TJPARAM_NOREALLOC, NO_REALLOCATION), "the fixed buffer");
    // 3. The image compressed into the buffer; the stream's size recorded as the buffer's.
    auto* destination = static_cast<unsigned char*>(stream->data());
    std::size_t size = stream->capacity();
    require(tj3Compress8(handle.get(), pixels.data(), static_cast<int>(width), 0, static_cast<int>(height), layout, &destination, &size),
            "the image");
    stream->set_size(size);
    return stream;
}

// RTM Dicom_05
void decode_jpeg (std::span<const std::uint8_t> stream, FrameShape expected, Iris::Format format,
                  std::span<std::uint8_t> pixels, std::optional<FrameColor> stored)
{
    const auto [layout, pixel_bytes] = layout_of(format);
    std::unique_ptr<void, decltype(&tj3Destroy)> handle(tj3Init(TJINIT_DECOMPRESS), &tj3Destroy);
    if (!handle) refuse("libjpeg-turbo could not create a decompressor");
    // A warning (a truncated or corrupt stream libjpeg-turbo would otherwise pad) is an error.
    const int stop_set = tj3Set(handle.get(), TJPARAM_STOPONWARNING, STOP_ON_WARNING);
    if (stop_set != 0) refuse(tj3GetErrorStr(handle.get()));
    const int header_read = tj3DecompressHeader(handle.get(), stream.data(), stream.size());
    if (header_read != 0)
        refuse("its header did not read from " + std::to_string(stream.size()) + " bytes: " + tj3GetErrorStr(handle.get()));
    // D3: the size comes from the stream and is compared with what the caller declares.
    const int columns = tj3Get(handle.get(), TJPARAM_JPEGWIDTH), rows = tj3Get(handle.get(), TJPARAM_JPEGHEIGHT);
    if (columns < 0 || rows < 0 || std::uint32_t(columns) != expected.columns || std::uint32_t(rows) != expected.rows)
        refuse("its header is " + std::to_string(columns) + " x " + std::to_string(rows) + " where " +
               std::to_string(expected.columns) + " x " + std::to_string(expected.rows) + " is declared");
    // libjpeg-turbo reads the stored color space from the stream's markers (JFIF, Adobe).
    if (stored) {
        const int space = tj3Get(handle.get(), TJPARAM_COLORSPACE);
        const bool is_match = (*stored == FrameColor::YCBCR && space == TJCS_YCbCr) ||
                              (*stored == FrameColor::RGB && space == TJCS_RGB);
        if (!is_match)
            refuse(std::string("it stores ") + color_space_name(space) +
                   " where the instance's PhotometricInterpretation declares " +
                   (*stored == FrameColor::YCBCR ? "YCbCr (YBR_FULL or YBR_FULL_422)" : "RGB"));
    }
    const int precision = tj3Get(handle.get(), TJPARAM_PRECISION);
    if (precision != SAMPLE_BITS) refuse("its samples are " + std::to_string(precision) + "-bit where 8-bit are decoded");
    const std::size_t needed = std::size_t(columns) * std::size_t(rows) * pixel_bytes;
    if (pixels.size() != needed)
        refuse("the destination holds " + std::to_string(pixels.size()) + " bytes where " + std::to_string(needed) + " are needed");
    const int decoded = tj3Decompress8(handle.get(), stream.data(), stream.size(), pixels.data(), 0, layout);
    if (decoded != 0) refuse(std::string("its stream did not decode: ") + tj3GetErrorStr(handle.get()));
}

void decode_jpeg_frame (std::span<const std::uint8_t> stream, FrameColor stored, FrameShape expected,
                        std::span<std::uint8_t> rgb)
{
    decode_jpeg(stream, expected, Iris::FORMAT_R8G8B8, rgb, stored);
}
} // END IRIS SLIDE NAMESPACE
