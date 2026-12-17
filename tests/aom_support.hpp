// Copyright (c) 2026 Aptix Bio
//
// RTM Decode_09, Api_04
// What the tests that need an AV1 stream Iris-Slide's encoder does not write share
// (Av1TileDecode_5.4, TileRead_12.6): one gray key frame by libaom, of any size, chroma and color.
#ifndef IrisSlideTestAomSupport_hpp
#define IrisSlideTestAomSupport_hpp
#include <algorithm>
#include <cstdint>
#include <memory>
#include <vector>

#include <aom/aom_encoder.h>
#include <aom/aomcx.h>
#include <catch2/catch_test_macros.hpp>

namespace aom_test {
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
/// One gray key frame of @p foreign, by libaom.
inline std::vector<std::uint8_t> foreign_stream(const Foreign& foreign)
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
} // namespace aom_test
#endif /* IrisSlideTestAomSupport_hpp */
