// Copyright (c) 2026 Aptix Bio
//
//
//  IrisSlideAv1Tiles.hpp
//  Iris
//
//  AV1 tiles (ARCHITECTURE D9, D22): a 256-pixel RGBA8 tile's focal planes as one bare AV1
//  stream, BT.601 at full range, 8-bit 4:2:0, encoded by libaom on one thread, so the same pixels
//  and quality give the same bytes on a given build and CPU path (D24).
//
#ifndef IrisSlideAv1Tiles_hpp
#define IrisSlideAv1Tiles_hpp
#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "IrisSlideGeometry.hpp"
#include "IrisSlideTypes.hpp"
#include "IrisSlideEncode.hpp"
#include "IrisSlideEncoderOptions.hpp"

namespace IrisSlide {
// RTM Encode_13
/// The bytes of one plane of a tile in 8-bit 4:2:0: Y, then U, then V.
constexpr std::size_t I420_TILE_BYTES = std::size_t{RECUT_TILE} * RECUT_TILE * 3 / 2;
/// The AV1 sequence profile the tiles are coded in: Main, 8- or 10-bit 4:2:0 (AV1 specification
/// 6.4.1, seq_profile 0), and the bit depth they are coded at (D22).
constexpr unsigned AV1_PROFILE_MAIN = 0;
constexpr unsigned AV1_BIT_DEPTH    = 8;
/// The quality scale callers pass (QUALITY_MIN to QUALITY_MAX) and libaom's quantizer range
/// (0, the finest, to 63), between which encode_av1_tile maps linearly.
constexpr std::uint32_t AV1_QUANTIZER_MAX = 63;
/// AV1's largest q-index, and the q-index steps one of libaom's quantizer steps spans (libaom's quantizer_to_qindex): a
/// device's encoder takes a q-index where libaom takes a quantizer.
constexpr std::uint32_t AV1_QINDEX_MAX = 255;
constexpr std::uint32_t AV1_QINDEX_PER_QUANTIZER = 4;
// RTM Encode_13 (TileEncoderSeam_48.3)
/// The quantizer @p quality (QUALITY_MIN to QUALITY_MAX) maps to, linearly: QUALITY_MAX the finest (0), QUALITY_MIN the
/// coarsest (AV1_QUANTIZER_MAX). The one mapping every tier's AV1 encode takes its step from.
constexpr std::uint32_t av1_quantizer (std::uint32_t quality) noexcept
{
    return (std::uint32_t(QUALITY_MAX) - quality) * AV1_QUANTIZER_MAX / std::uint32_t(QUALITY_MAX - QUALITY_MIN);
}
/// The q-index of av1_quantizer(@p quality), as libaom's quantizer_to_qindex gives it, so a device's encode and libaom's
/// quantize at the same step.
constexpr std::uint32_t av1_qindex (std::uint32_t quality) noexcept
{
    const std::uint32_t quantizer = av1_quantizer(quality);
    return quantizer >= AV1_QUANTIZER_MAX ? AV1_QINDEX_MAX : quantizer * AV1_QINDEX_PER_QUANTIZER;
}
// RTM Encode_16
/// libaom's fastest speed setting in good-quality mode (0 is its slowest). An encode's effort
/// counts down from it, so EFFORT_MIN is libaom's 6 and EFFORT_MAX its 0 (decided 2026-11-27):
/// one five-plane tissue tile at quality 90 took 87 ms and 37.4 KB at 6, about 1 s and 35.6 KB at 1
/// (macOS arm64, 2026-11-27).
constexpr int AV1_FASTEST_CPU_USED = 6;
static_assert(AV1_FASTEST_CPU_USED == EFFORT_MAX, "each effort is one of libaom's good-quality speeds");
// RTM Encode_16 (Av1AllIntra_47.3)
/// libaom's speed for a tile of one focal plane at effort 0, in its all-intra usage (0 slowest, 9 fastest).
/// Picked 2026-12-12 from a sweep of whole encodes (av1, quality 80, the default cipher, M5 Pro, 18 threads)
/// against good-quality speed 6: at 8, RMS2272 (a case of the public RMS-Mutation-Prediction collection, D27) took 28.0 s against 83.7, RMS2252 22.4 s against 86.9 and
/// RMS2279 17.3 s against 50.4, for 8.0%, 0.2% and 2.8% more bytes and a final PSNR 0.02, 0.05 and 0.17 dB
/// lower; at 9, 15.8%, 5.3% and 7.1% more bytes (the encode-speed analysis, 2026-12-12).
constexpr int AV1_ALL_INTRA_FASTEST_CPU_USED = 8;
static_assert(AV1_ALL_INTRA_FASTEST_CPU_USED >= EFFORT_MAX, "every effort is one of libaom's all-intra speeds");

/// The libaom usage a tile is encoded in: all-intra for a tile of one focal plane, which predicts from
/// nothing but itself, and good quality for a Z-stack, whose planes predict from the ones before them.
enum class Av1Usage { GOOD_QUALITY, ALL_INTRA };
/// What encode_av1_tile asks libaom for: its usage, its speed and the most frames between key frames.
struct Av1Settings {
    Av1Usage      usage;
    int           cpu_used;
    unsigned      key_frame_distance;
};
/// The settings for a tile of @p planes focal planes at @p effort (Encode_16): one plane, the all-intra
/// usage at speed AV1_ALL_INTRA_FASTEST_CPU_USED - effort, every frame a key frame; more, the good-quality
/// usage at AV1_FASTEST_CPU_USED - effort, one key frame opening the stack.
Av1Settings av1_settings (std::size_t planes, Effort effort) noexcept;

/// RTM Encode_40: AV1's OBU header byte (AV1 specification 5.3.2): obu_type in bits 6 to 3, obu_has_size_field in bit 1.
enum class ObuType : std::uint8_t { SEQUENCE_HEADER = 1, TEMPORAL_DELIMITER = 2 };
constexpr unsigned OBU_TYPE_SHIFT = 3;
constexpr std::uint8_t OBU_TYPE_MASK = 0xF;
constexpr std::uint8_t OBU_HAS_SIZE_FIELD = 0x02;
constexpr std::uint8_t OBU_SIZE_EMPTY = 0x00;   // a temporal delimiter's obu_size: it carries no payload
/// The temporal delimiter that opens each tile's stream: its header, with a size field, and its size of 0.
constexpr std::array<std::uint8_t, 2> TEMPORAL_DELIMITER = {
    std::uint8_t(std::uint8_t(ObuType::TEMPORAL_DELIMITER) << OBU_TYPE_SHIFT | OBU_HAS_SIZE_FIELD), OBU_SIZE_EMPTY};
constexpr std::uint8_t OBU_EXTENSION_FLAG = 0x04;
/// The sequence header's first byte (AV1 specification 5.5.1): seq_profile in bits 7 to 5, still_picture in bit 4,
/// reduced_still_picture_header in bit 3.
constexpr std::uint8_t STILL_PICTURE_BIT = 0x10, REDUCED_STILL_PICTURE_HEADER_BIT = 0x08;
constexpr std::uint8_t LEB128_MORE = 0x80;   // a leb128 byte with more bytes after it (AV1 specification 4.10.5)
constexpr ObuType obu_type_of (std::uint8_t header) noexcept
{
    return ObuType(header >> OBU_TYPE_SHIFT & OBU_TYPE_MASK);
}

/// @p pixels (RECUT_TILE² pixels of @p format: FORMAT_R8G8B8A8, the pyramid's tiles, or FORMAT_R8G8B8, RTM Encode_35's
/// tile arena slots) as 8-bit 4:2:0 with BT.601 coefficients at full range, the color D22 states: libyuv's ABGRToJ420
/// for RGBA (libyuv's ABGR is R, G, B, A in memory) and RAWToJ420 for RGB (its RAW is R, G, B), which share their
/// coefficients. Throws std::invalid_argument for another format, or when @p pixels is not a tile's size.
std::vector<std::uint8_t> tile_to_i420 (std::span<const std::uint8_t> pixels, Iris::Format format);

/// A tile's focal planes as one bare AV1 stream (D9, D22), @p planes, each a tile of @p format (tile_to_i420's), in the
/// order they are coded:
/// Z order, the first plane first (Q24, resolved 2026-11-27); a tile of one plane is a stack of
/// one. Each plane is one temporal unit: a temporal
/// delimiter, then, in the first unit only, the sequence header (profile Main, 8-bit 4:2:0,
/// BT.601 matrix coefficients at full range; for one plane the full still-picture header, which
/// every decoder reads), then the frame, each OBU with its size field. The first plane is
/// the key frame and every later plane an inter frame predicted from the ones before it. @p
/// quality is QUALITY_MIN to QUALITY_MAX, mapped onto libaom's quantizer range, and @p effort
/// EFFORT_MIN to EFFORT_MAX, libaom's usage and speed as av1_settings gives them. Throws
/// std::invalid_argument for no planes, a wrong-sized plane, or a quality or effort outside its
/// range, and std::runtime_error naming libaom's error when an encode fails.
std::vector<std::uint8_t> encode_av1_tile (std::span<const std::span<const std::uint8_t>> planes, std::uint32_t quality,
                                           Effort effort = EFFORT_DEFAULT, Iris::Format format = Iris::FORMAT_R8G8B8A8);
} // namespace IrisSlide
#endif /* IrisSlideAv1Tiles_hpp */
