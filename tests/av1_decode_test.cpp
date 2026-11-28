// RTM Decode_09
// Av1TileDecode_5.4 (ARCHITECTURE D28): AV1 tiles decoded by Iris-Slide. The streams are the
// encoder's own (encode_av1_tile) and libaom's where a stream the encoder never writes is needed;
// what a decode gives is compared with dav1d's frames, read by the tests' own decoder
// (dav1d_support.hpp), converted here by the formula in exact ratios.
#include <algorithm>
#include <array>
#include <memory>
#include <cmath>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include <aom/aom_encoder.h>
#include <aom/aomcx.h>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_exception.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "IrisSlideAv1Decode.hpp"
#include "IrisSlideAv1Tiles.hpp"
#include "dav1d_support.hpp"

using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::MessageMatches;

namespace {
constexpr std::size_t SIDE = IrisSlide::RECUT_TILE;
constexpr std::size_t RGB = 3;
constexpr std::uint16_t STACK = 5;

/// A tile whose every plane is its own pattern: colour gradients moved by the plane's number.
std::vector<std::uint8_t> pattern(std::uint16_t plane)
{
    constexpr std::size_t STEP = 37;   // pixels each plane's gradients move by
    std::vector<std::uint8_t> rgba(IrisSlide::TILE_BYTES);
    for (std::size_t i = 0; i < SIDE * SIDE; ++i) {
        const std::size_t x = i % SIDE + plane * STEP, y = i / SIDE + plane * STEP;
        rgba[i * IrisSlide::RGBA_BYTES + 0] = std::uint8_t(x);
        rgba[i * IrisSlide::RGBA_BYTES + 1] = std::uint8_t(y);
        rgba[i * IrisSlide::RGBA_BYTES + 2] = std::uint8_t((x + y) / 2);
        rgba[i * IrisSlide::RGBA_BYTES + 3] = 0xFF;
    }
    return rgba;
}
std::vector<std::uint8_t> stream_of(std::uint16_t planes)
{
    std::vector<std::vector<std::uint8_t>> tiles;
    for (std::uint16_t p = 0; p < planes; ++p) tiles.push_back(pattern(p));
    const std::vector<std::span<const std::uint8_t>> spans(tiles.begin(), tiles.end());
    return IrisSlide::encode_av1_tile(spans, IrisSlide::QUALITY_DEFAULT);
}
std::vector<std::uint8_t> decoded(std::span<const std::uint8_t> stream, std::uint16_t plane, Iris::Format format, std::size_t channels)
{
    std::vector<std::uint8_t> out(SIDE * SIDE * channels);
    IrisSlide::decode_av1_tile(stream, plane, format, out);
    return out;
}
/// floor(@p n / @p d + 1/2) for d > 0: the exact quotient rounded half up.
constexpr std::int64_t half_up(std::int64_t n, std::int64_t d)
{
    const std::int64_t top = 2 * n + d, bottom = 2 * d;
    return top / bottom - (top % bottom < 0 ? 1 : 0);
}
constexpr std::uint8_t byte_of(std::int64_t v) { return std::uint8_t(std::clamp<std::int64_t>(v, 0, 255)); }
/// ITU-T T.871's YCbCr to RGB in exact ratios: 1.402 = 701/500, 1.772 = 443/250, and green's two
/// coefficients, 0.114 x 1.772 / 0.587 and 0.299 x 1.402 / 0.587, over their common denominator.
std::array<std::uint8_t, RGB> exact(int y, int cb, int cr)
{
    constexpr std::int64_t GREEN = 293500, CB_GREEN = 101004, CR_GREEN = 209599;
    return {byte_of(y + half_up(701 * (cr - 128), 500)), byte_of(y + half_up(-CB_GREEN * (cb - 128) - CR_GREEN * (cr - 128), GREEN)),
            byte_of(y + half_up(443 * (cb - 128), 250))};
}
/// A stream Iris-Slide's encoder does not write, and what its refusal names.
struct Foreign {
    const char*                  what;
    unsigned                     side;
    aom_img_fmt_t                layout;
    unsigned                     profile;   // AV1 specification 6.4.1: 0 is Main (4:2:0), 1 is High (4:4:4)
    aom_matrix_coefficients_t    matrix;
    aom_color_range_t            range;
    const char*                  named;
};
/// One grey key frame of @p foreign, by libaom.
std::vector<std::uint8_t> foreign_stream(const Foreign& foreign)
{
    constexpr unsigned ALIGNMENT = 16;
    aom_codec_enc_cfg_t config;
    REQUIRE(aom_codec_enc_config_default(aom_codec_av1_cx(), &config, AOM_USAGE_GOOD_QUALITY) == AOM_CODEC_OK);
    config.g_w = config.g_h = foreign.side;
    config.g_profile = foreign.profile;
    config.g_lag_in_frames = 0;
    aom_codec_ctx_t codec {};
    REQUIRE(aom_codec_enc_init(&codec, aom_codec_av1_cx(), &config, 0) == AOM_CODEC_OK);
    const std::unique_ptr<aom_codec_ctx_t, decltype(&aom_codec_destroy)> owned(&codec, &aom_codec_destroy);
    REQUIRE(aom_codec_control(&codec, AV1E_SET_MATRIX_COEFFICIENTS, int(foreign.matrix)) == AOM_CODEC_OK);
    REQUIRE(aom_codec_control(&codec, AV1E_SET_COLOR_RANGE, int(foreign.range)) == AOM_CODEC_OK);
    const std::unique_ptr<aom_image_t, decltype(&aom_img_free)> image(aom_img_alloc(nullptr, foreign.layout, foreign.side, foreign.side, ALIGNMENT), &aom_img_free);
    REQUIRE(image);
    std::fill_n(image->img_data, image->sz, std::uint8_t{128});
    image->mc = foreign.matrix;
    image->range = foreign.range;
    REQUIRE(aom_codec_encode(&codec, image.get(), 0, 1, AOM_EFLAG_FORCE_KF) == AOM_CODEC_OK);
    std::vector<std::uint8_t> out;
    aom_codec_iter_t at = nullptr;
    for (const aom_codec_cx_pkt_t* packet = aom_codec_get_cx_data(&codec, &at); packet; packet = aom_codec_get_cx_data(&codec, &at)) {
        const auto* bytes = static_cast<const std::uint8_t*>(packet->data.frame.buf);
        out.insert(out.end(), bytes, bytes + packet->data.frame.sz);
    }
    REQUIRE_FALSE(out.empty());
    return out;
}
} // namespace

TEST_CASE("An AV1 tile of another size, chroma or colour is refused, naming what it is", "[Decode_09]")
{
    const auto foreign = GENERATE(
        Foreign {"half the side", SIDE / 2, AOM_IMG_FMT_I420, 0, AOM_CICP_MC_BT_601, AOM_CR_FULL_RANGE, "128 x 128"},
        Foreign {"twice the side", SIDE * 2, AOM_IMG_FMT_I420, 0, AOM_CICP_MC_BT_601, AOM_CR_FULL_RANGE, "dav1d"},
        Foreign {"4:4:4", SIDE, AOM_IMG_FMT_I444, 1, AOM_CICP_MC_BT_601, AOM_CR_FULL_RANGE, "4:2:0 is read"},
        Foreign {"BT.709", SIDE, AOM_IMG_FMT_I420, 0, AOM_CICP_MC_BT_709, AOM_CR_FULL_RANGE, "matrix coefficients 1"},
        Foreign {"studio range", SIDE, AOM_IMG_FMT_I420, 0, AOM_CICP_MC_BT_601, AOM_CR_STUDIO_RANGE, "colour range 0"});
    INFO(foreign.what);
    const auto stream = foreign_stream(foreign);
    std::vector<std::uint8_t> out(SIDE * SIDE * RGB);
    CHECK_THROWS_MATCHES(IrisSlide::decode_av1_tile(stream, 0, Iris::FORMAT_R8G8B8, out), std::runtime_error,
                         MessageMatches(ContainsSubstring(foreign.named)));
}

TEST_CASE("Each plane of an AV1 tile decodes to its own frame's pixels, BT.601 full range", "[Decode_09]")
{
    const auto stream = stream_of(STACK);
    const auto frames = dav1d_test::decode(stream);
    REQUIRE(frames.size() == STACK);
    for (std::uint16_t plane = 0; plane < STACK; ++plane) {
        INFO("plane " << plane);
        const auto rgb = decoded(stream, plane, Iris::FORMAT_R8G8B8, RGB);
        std::size_t differ = 0;
        for (std::size_t i = 0; i < SIDE * SIDE; ++i) {
            const std::size_t chroma = (i / SIDE / 2) * dav1d_test::CHROMA_SIDE + (i % SIDE) / 2;
            const auto pixel = exact(frames[plane].luma[i], frames[plane].cb[chroma], frames[plane].cr[chroma]);
            differ += !std::equal(pixel.begin(), pixel.end(), rgb.begin() + std::ptrdiff_t(i * RGB));
        }
        CHECK(differ == 0);
    }
}

TEST_CASE("The colour rule is the exact BT.601 formula rounded half up, for every Y, Cb and Cr", "[Decode_09]")
{
    constexpr int VALUES = 256;
    std::size_t differ = 0;
    for (int y = 0; y < VALUES; ++y)
        for (int cb = 0; cb < VALUES; ++cb)
            for (int cr = 0; cr < VALUES; ++cr)
                differ += IrisSlide::rgb_of_ycbcr(std::uint8_t(y), std::uint8_t(cb), std::uint8_t(cr)) != exact(y, cb, cr);
    CHECK(differ == 0);
}

TEST_CASE("An AV1 tile's four layouts hold the same colours, alpha opaque", "[Decode_09]")
{
    const auto stream = stream_of(1);
    const auto rgb = decoded(stream, 0, Iris::FORMAT_R8G8B8, RGB), bgr = decoded(stream, 0, Iris::FORMAT_B8G8R8, RGB);
    const auto rgba = decoded(stream, 0, Iris::FORMAT_R8G8B8A8, RGB + 1), bgra = decoded(stream, 0, Iris::FORMAT_B8G8R8A8, RGB + 1);
    std::size_t differ = 0;
    for (std::size_t i = 0; i < SIDE * SIDE; ++i) {
        for (std::size_t c = 0; c < RGB; ++c) {
            const std::uint8_t value = rgb[i * RGB + c];
            differ += bgr[i * RGB + RGB - 1 - c] != value || rgba[i * (RGB + 1) + c] != value || bgra[i * (RGB + 1) + RGB - 1 - c] != value;
        }
        differ += rgba[i * (RGB + 1) + RGB] != 0xFF || bgra[i * (RGB + 1) + RGB] != 0xFF;
    }
    CHECK(differ == 0);
}

TEST_CASE("The middle plane is the one shown when none is named", "[Decode_09]")
{
    CHECK(IrisSlide::shown_plane(1) == 0);
    CHECK(IrisSlide::shown_plane(2) == 1);
    CHECK(IrisSlide::shown_plane(STACK) == 2);
}

TEST_CASE("An AV1 tile the decode cannot give whole is refused, naming what differs", "[Decode_09]")
{
    const auto stream = stream_of(2);
    std::vector<std::uint8_t> out(SIDE * SIDE * RGB);
    const auto decode = [&out](std::span<const std::uint8_t> bytes, std::uint16_t plane) {
        IrisSlide::decode_av1_tile(bytes, plane, Iris::FORMAT_R8G8B8, out);
    };
    CHECK_THROWS_MATCHES(decode(stream, 2), std::runtime_error, MessageMatches(ContainsSubstring("plane 2") && ContainsSubstring("2 frames")));
    CHECK_THROWS_MATCHES(decode(std::span(stream).first(stream.size() / 8), 0), std::runtime_error, MessageMatches(ContainsSubstring("AV1")));
    CHECK_THROWS_MATCHES(decode({}, 0), std::runtime_error, MessageMatches(ContainsSubstring("empty")));
    const std::vector<std::uint8_t> noise(1024, 0xA5);
    CHECK_THROWS_MATCHES(decode(noise, 0), std::runtime_error, MessageMatches(ContainsSubstring("AV1")));
    std::vector<std::uint8_t> small(out.size() - 1);
    CHECK_THROWS_MATCHES(IrisSlide::decode_av1_tile(stream, 0, Iris::FORMAT_R8G8B8, small), std::runtime_error,
                         MessageMatches(ContainsSubstring(std::to_string(small.size())) && ContainsSubstring(std::to_string(out.size()))));
}

TEST_CASE("An AV1 tile cut short or with a byte flipped, sampled along the stream, decodes or is refused", "[Decode_09]")
{
    constexpr std::size_t STRIDE = 97;   // a prime, so the cuts and flips fall at every alignment
    const auto stream = stream_of(2);
    std::vector<std::uint8_t> out(SIDE * SIDE * RGB);
    std::size_t decodes = 0, refusals = 0;
    const auto attempt = [&out, &decodes, &refusals](std::span<const std::uint8_t> bytes) {
        try {
            IrisSlide::decode_av1_tile(bytes, 1, Iris::FORMAT_R8G8B8, out);
            ++decodes;
        } catch (const std::runtime_error&) {
            ++refusals;
        }
    };
    const std::size_t samples = (stream.size() + STRIDE - 1) / STRIDE;
    for (std::size_t cut = 0; cut < stream.size(); cut += STRIDE) attempt(std::span(stream).first(cut));
    CHECK(refusals == samples);   // the second plane is the stream's end, so no cut holds it whole
    for (std::size_t at = 0; at < stream.size(); at += STRIDE) {
        auto flipped = stream;
        flipped[at] ^= 0xFF;
        attempt(flipped);
    }
    CHECK(decodes + refusals == 2 * samples);   // every one returned or threw; the sanitizer runs check its accesses
}
