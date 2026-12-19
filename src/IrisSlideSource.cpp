// Copyright (c) 2026 Aptix Bio
//
//
//  IrisSlideSource.cpp
//  Iris
//
//  The source table and the frame-codec funnel: the only places a container or a codec is named.
//
#include "IrisSlideSource.hpp"

#include <array>
#include <stdexcept>
#include <string>

#include "IrisSlideDicomSource.hpp"
#include "IrisSlideFrameCodec.hpp"
#include "IrisSlideJpegFrames.hpp"
#if IRIS_SLIDE_IRIS_HTJ2K
#include <IrisHtj2k.hpp>   // the one file that reaches Iris-HTJ2K's CPU codec
#endif

namespace IrisSlide {
namespace {
/// One kind of source: its name, the test that recognizes its files, and what opens one.
struct SourceKind {
    const char* name;
    bool (*recognizes) (const std::filesystem::path&);
    std::unique_ptr<Source> (*open) (const std::filesystem::path&);
};
// RTM Encode_10: one row per kind of source the encoder reads (Q23: DICOM first).
constexpr std::array<SourceKind, 1> SOURCE_KINDS {{
    {"DICOM", is_dicom_file, open_dicom_source},
}};
} // namespace

std::unique_ptr<Source> open_source (const std::filesystem::path& path)
{
    if (!std::filesystem::is_regular_file(path))
        throw std::runtime_error("the encoder's source " + path.string() + " is not a file");
    std::string declined;
    for (const auto& kind : SOURCE_KINDS) {
        if (kind.recognizes(path)) return kind.open(path);
        declined += std::string(declined.empty() ? "" : ", ") + kind.name;
    }
    throw std::runtime_error("the encoder's source " + path.string() + " is no kind it reads (" + declined + ")");
}


#if IRIS_SLIDE_IRIS_HTJ2K
Iris::Result decode_htj2k_frame (std::span<const std::uint8_t> codestream, FrameShape shape, std::span<std::uint8_t> rgb) noexcept
{
    // Pre: rgb holds shape's pixels, RGB_BYTES each.
    Iris::Htj2k::FrameInfo info;
    const Iris::Result read = Iris::Htj2k::read_frame_info(codestream, info);
    if (read.failed()) return read;
    if (info.width != shape.columns || info.height != shape.rows || rgb.size() != std::size_t{info.width} * info.height * RGB_BYTES)
        return Iris::Result::failure(Iris::Domain::IRIS_SLIDE, IrisSlide::SlideError::ENCODER_FAILED,
                                     "an HTJ2K frame of " + std::to_string(info.width) + " x " + std::to_string(info.height) +
                                         " where the source declares " + std::to_string(shape.columns) + " x " +
                                         std::to_string(shape.rows) + " into " + std::to_string(rgb.size()) + " bytes");
    return Iris::Htj2k::decode_frame(codestream, rgb, Iris::SIMD::PixelLayout::RGB);
}
#endif

void decode_frame (SourceCodec codec, FrameColor color, std::span<const std::uint8_t> bytes, FrameShape shape,
                   std::span<std::uint8_t> rgb)
{
    switch (codec) {
        case SourceCodec::HTJ2K:
#if IRIS_SLIDE_IRIS_HTJ2K
            // Iris-HTJ2K decodes the subset it reads, a frame whose color transform its YCbCr photometric says is
            // on; OpenJPEG decodes, or refuses, any other (FramesThroughSimd_46.3).
            if (color == FrameColor::YCBCR) {
                const Iris::Result decoded = decode_htj2k_frame(bytes, shape, rgb);
                if (decoded.succeeded()) return;
            }
#endif
            [[fallthrough]];
        case SourceCodec::JPEG_2000:
            decode_jpeg2000_frame(bytes, color, shape, rgb);
            return;
        case SourceCodec::JPEG:
            decode_jpeg_frame(bytes, color, shape, rgb);
            return;
    }
    throw std::runtime_error("decode_frame was given an unknown source codec " + std::to_string(int(codec)));
}
} // END IRIS SLIDE NAMESPACE
