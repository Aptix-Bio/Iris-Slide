// Copyright (c) 2026 Aptix Bio
//
//
//  IrisSlideAv1Tiles.cpp
//  Iris
//
//  Av1TileEncode_27 (ARCHITECTURE D22, D24): a tile is converted to 4:2:0 here, and libaom encodes it. The
//  libaom calls live here alone, so the codec's C API, its status codes and its context's lifetime
//  stay behind the two functions IrisSlideAv1Tiles.hpp declares.
//
#include "IrisSlideAv1Tiles.hpp"

#include <algorithm>
#include <array>
#include <stdexcept>
#include <string>

#include <aom/aom_encoder.h>
#include <aom/aomcx.h>

#include "IrisSlideEncoderOptions.hpp"

namespace IrisSlide {
namespace {
constexpr std::size_t TILE_PIXELS = std::size_t{RECUT_TILE} * RECUT_TILE;
constexpr std::uint32_t CHROMA_SIDE = RECUT_TILE / 2;   // 4:2:0 halves each axis
/// libaom's timebase: plane n is at time n, one unit long, since a stack carries no timing.
constexpr int TIMEBASE_DENOMINATOR = 1;
constexpr unsigned long FRAME_DURATION = 1;

/// An initialized libaom encoder, destroyed at scope exit.
struct EncoderContext {
    aom_codec_ctx_t codec {};
    bool            is_initialized = false;
    EncoderContext() = default;
    EncoderContext(const EncoderContext&) = delete;
    EncoderContext& operator=(const EncoderContext&) = delete;
    ~EncoderContext() { if (is_initialized) aom_codec_destroy(&codec); }
};

/// Throws naming @p what and libaom's error when @p status is not AOM_CODEC_OK.
void check (const aom_codec_ctx_t& codec, aom_codec_err_t status, const char* what)
{
    if (status == AOM_CODEC_OK) return;
    const char* detail = aom_codec_error_detail(&codec);
    throw std::runtime_error(std::string("libaom: ") + what + " failed: " + aom_codec_err_to_string(status) +
                             (detail ? std::string(" (") + detail + ")" : std::string()));
}

/// Appends every compressed packet @p codec holds to @p stream.
void drain (aom_codec_ctx_t& codec, std::vector<std::uint8_t>& stream)
{
    aom_codec_iter_t iterator = nullptr;
    for (const aom_codec_cx_pkt_t* packet = aom_codec_get_cx_data(&codec, &iterator); packet != nullptr;
         packet = aom_codec_get_cx_data(&codec, &iterator)) {
        if (packet->kind != AOM_CODEC_CX_FRAME_PKT) continue;   // statistics packets carry no stream bytes
        const auto* bytes = static_cast<const std::uint8_t*>(packet->data.frame.buf);
        stream.insert(stream.end(), bytes, bytes + packet->data.frame.sz);
    }
}

/// BT.601's weights of red, green and blue in 256ths, at full range: Y's, all added; U's, blue less the other two; V's,
/// red less the other two. rgb_to_nv12.comp has the same.
constexpr std::array<int, 3> Y_WEIGHTS {77, 150, 29}, U_WEIGHTS {43, 85, 128}, V_WEIGHTS {128, 107, 21};

// RTM Encode_13
/// One tile's @p pixels, @p PixelBytes each, red, green and blue first, as BT.601 4:2:0 at full range in 8-bit weights:
/// Y a pixel, and U and V of each 2 x 2 block's rounded average, every one rounded to the nearest level. libyuv's J420
/// is this arithmetic but for U and V, which it rounds down, half a level low on average, a green cast once decoded.
/// src/video-ext/rgb_to_nv12.comp is the same on the GPU, held to it byte for byte (tests/video_nv12_test.cpp).
template <std::size_t PixelBytes>
void convert_to_i420 (const std::uint8_t* pixels, std::uint8_t* i420)
{
    constexpr std::size_t ROW_BYTES = std::size_t{RECUT_TILE} * PixelBytes;
    constexpr int HALF = 128;                  // of the weights' 256, which rounds
    constexpr int NO_COLOR = 128 * 256;        // U and V of a gray, 128, in the weights' scale
    constexpr int LEVEL_MOST = 255;            // pure blue's U and pure red's V come to 256
    std::uint8_t* y = i420;
    std::uint8_t* u = y + TILE_PIXELS;
    std::uint8_t* v = u + std::size_t{CHROMA_SIDE} * CHROMA_SIDE;
    for (std::size_t p = 0; p < TILE_PIXELS; ++p) {
        const std::uint8_t* rgb = pixels + p * PixelBytes;
        y[p] = std::uint8_t((Y_WEIGHTS[0] * rgb[0] + Y_WEIGHTS[1] * rgb[1] + Y_WEIGHTS[2] * rgb[2] + HALF) >> 8);
    }
    for (std::size_t row = 0; row < CHROMA_SIDE; ++row) {
        const std::uint8_t* top = pixels + row * 2 * ROW_BYTES;
        const std::uint8_t* bottom = top + ROW_BYTES;
        for (std::size_t x = 0; x < CHROMA_SIDE; ++x) {
            const auto average = [top, bottom, left = x * 2 * PixelBytes](std::size_t channel) {
                const std::size_t a = left + channel, b = a + PixelBytes;
                return (top[a] + top[b] + bottom[a] + bottom[b] + 2) >> 2;
            };
            const int red = average(0), green = average(1), blue = average(2);
            const int blue_less = U_WEIGHTS[2] * blue - U_WEIGHTS[1] * green - U_WEIGHTS[0] * red;
            const int red_less = V_WEIGHTS[0] * red - V_WEIGHTS[1] * green - V_WEIGHTS[2] * blue;
            u[row * CHROMA_SIDE + x] = std::uint8_t(std::min((blue_less + NO_COLOR + HALF) >> 8, LEVEL_MOST));
            v[row * CHROMA_SIDE + x] = std::uint8_t(std::min((red_less + NO_COLOR + HALF) >> 8, LEVEL_MOST));
        }
    }
}

/// The conversion of a tile layout, and the layout's bytes a pixel.
struct Converter {
    decltype(&convert_to_i420<RGB_BYTES>) convert;
    std::size_t                           pixel_bytes;
};
Converter converter_of (Iris::Format format)
{
    switch (format) {
        case Iris::FORMAT_R8G8B8A8: return {&convert_to_i420<RGBA_BYTES>, RGBA_BYTES};
        case Iris::FORMAT_R8G8B8:   return {&convert_to_i420<RGB_BYTES>, RGB_BYTES};
        case Iris::FORMAT_UNDEFINED:
        case Iris::FORMAT_B8G8R8:
        case Iris::FORMAT_B8G8R8A8: break;
    }
    throw std::invalid_argument("an AV1 tile's format " + std::to_string(int(format)) + " is not FORMAT_R8G8B8A8 or FORMAT_R8G8B8");
}
} // namespace

// RTM Encode_13, Encode_35
std::vector<std::uint8_t> tile_to_i420 (std::span<const std::uint8_t> pixels, Iris::Format format)
{
    const Converter converter = converter_of(format);
    const std::size_t tile_bytes = TILE_PIXELS * converter.pixel_bytes;
    if (pixels.size() != tile_bytes)
        throw std::invalid_argument("an AV1 tile takes " + std::to_string(tile_bytes) + " bytes at " + std::to_string(converter.pixel_bytes) +
                                    " a pixel; this one has " + std::to_string(pixels.size()));
    std::vector<std::uint8_t> i420(I420_TILE_BYTES);
    converter.convert(pixels.data(), i420.data());
    return i420;
}

// RTM Encode_16 (Av1AllIntra_47.3)
Av1Settings av1_settings (std::size_t planes, Effort effort) noexcept
{
    if (planes == 1) return {.usage = Av1Usage::ALL_INTRA, .cpu_used = AV1_ALL_INTRA_FASTEST_CPU_USED - int(effort), .key_frame_distance = 0};
    return {.usage = Av1Usage::GOOD_QUALITY, .cpu_used = AV1_FASTEST_CPU_USED - int(effort), .key_frame_distance = static_cast<unsigned>(planes)};
}

// RTM Encode_13
std::vector<std::uint8_t> encode_av1_tile (std::span<const std::span<const std::uint8_t>> planes, std::uint32_t quality,
                                           Effort effort, Iris::Format format)
{
    if (planes.empty()) throw std::invalid_argument("an AV1 tile needs at least one focal plane");
    if (quality < std::uint32_t{QUALITY_MIN} || quality > std::uint32_t{QUALITY_MAX})
        throw std::invalid_argument("AV1 quality " + std::to_string(quality) + " is outside " + std::to_string(QUALITY_MIN) +
                                    "-" + std::to_string(QUALITY_MAX));
    if (effort > EFFORT_MAX)
        throw std::invalid_argument("AV1 effort " + std::to_string(int(effort)) + " is outside " + std::to_string(int(EFFORT_MIN)) +
                                    "-" + std::to_string(int(EFFORT_MAX)));
    std::vector<std::vector<std::uint8_t>> i420;
    i420.reserve(planes.size());
    for (const auto plane : planes) i420.push_back(tile_to_i420(plane, format));
    const std::size_t count = i420.size();
    aom_codec_iface_t* av1 = aom_codec_av1_cx();
    aom_codec_enc_cfg_t config {};
    EncoderContext context;
    const Av1Settings settings = av1_settings(count, effort);
    const unsigned usage = settings.usage == Av1Usage::ALL_INTRA ? AOM_USAGE_ALL_INTRA : AOM_USAGE_GOOD_QUALITY;
    check(context.codec, aom_codec_enc_config_default(av1, &config, usage), "aom_codec_enc_config_default");
    config.g_w = RECUT_TILE;
    config.g_h = RECUT_TILE;
    config.g_profile = AV1_PROFILE_MAIN;
    config.g_bit_depth = AOM_BITS_8;
    config.g_input_bit_depth = AV1_BIT_DEPTH;
    config.g_threads = 1;                    // one thread per tile: the same bytes at any concurrency (D24)
    config.g_lag_in_frames = 0;              // no look-ahead: each plane is emitted as it is given
    config.g_limit = static_cast<unsigned int>(count);   // one plane makes a still picture's header
    config.full_still_picture_hdr = 1;       // that header in full, which every decoder reads (D22)
    config.kf_max_dist = settings.key_frame_distance;   // a stack: one key frame, the first plane; one plane: all-intra's 0
    config.g_timebase = {1, TIMEBASE_DENOMINATOR};
    config.rc_end_usage = AOM_Q;             // constant quantizer: quality alone sets the size
    const std::uint32_t quantizer = av1_quantizer(quality);
    // Every plane at that quantizer, the key frame included: without the range pinned, libaom's
    // rate control gives a key frame that later planes reference a finer one (found 2026-11-27: a
    // five-plane tissue tile at quality 90 had its key frame at q-index 2 and the rest at 24, 2.63
    // times that plane's bytes alone).
    config.rc_min_quantizer = quantizer;
    config.rc_max_quantizer = quantizer;
    check(context.codec, aom_codec_enc_init(&context.codec, av1, &config, 0), "aom_codec_enc_init");
    context.is_initialized = true;

    check(context.codec, aom_codec_control(&context.codec, AOME_SET_CQ_LEVEL, static_cast<int>(quantizer)), "AOME_SET_CQ_LEVEL");
    check(context.codec, aom_codec_control(&context.codec, AOME_SET_CPUUSED, settings.cpu_used), "AOME_SET_CPUUSED");
    check(context.codec, aom_codec_control(&context.codec, AV1E_SET_ROW_MT, 0), "AV1E_SET_ROW_MT");
    check(context.codec, aom_codec_control(&context.codec, AV1E_SET_COLOR_RANGE, AOM_CR_FULL_RANGE), "AV1E_SET_COLOR_RANGE");
    check(context.codec, aom_codec_control(&context.codec, AV1E_SET_MATRIX_COEFFICIENTS, AOM_CICP_MC_BT_601),
          "AV1E_SET_MATRIX_COEFFICIENTS");

    std::vector<std::uint8_t> stream;
    for (std::size_t plane = 0; plane < i420.size(); ++plane) {
        aom_image_t image {};
        if (aom_img_wrap(&image, AOM_IMG_FMT_I420, RECUT_TILE, RECUT_TILE, 1, const_cast<std::uint8_t*>(i420[plane].data())) == nullptr)
            throw std::runtime_error("libaom: aom_img_wrap refused plane " + std::to_string(plane));
        image.range = AOM_CR_FULL_RANGE;
        image.mc = AOM_CICP_MC_BT_601;
        check(context.codec, aom_codec_encode(&context.codec, &image, aom_codec_pts_t(plane), FRAME_DURATION, 0), "aom_codec_encode");
        drain(context.codec, stream);
    }
    check(context.codec, aom_codec_encode(&context.codec, nullptr, 0, FRAME_DURATION, 0), "aom_codec_encode (flush)");
    drain(context.codec, stream);
    if (stream.empty()) throw std::runtime_error("libaom: the encode of " + std::to_string(count) + " AV1 plane(s) wrote no bytes");
    return stream;
}
} // namespace IrisSlide
