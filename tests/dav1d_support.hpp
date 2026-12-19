// Copyright (c) 2026 Aptix Bio
//
// RTM Encode_13, Testing_05
// What the tests that read AV1 tiles back share (Av1TileEncode_27, DecodeGoldens_30): dav1d's
// handles owned, and every plane of a tile's stream decoded with its headers and its 4:2:0 planes.
#ifndef IrisSlideTestDav1dSupport_hpp
#define IrisSlideTestDav1dSupport_hpp
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <dav1d/dav1d.h>

#include "IrisSlideGeometry.hpp"

namespace dav1d_test {
constexpr std::size_t SIDE = IrisSlide::RECUT_TILE;
constexpr std::size_t CHROMA_STEP = 2;          // 4:2:0: one chroma sample per 2 x 2 pixels
constexpr std::size_t CHROMA_SIDE = SIDE / CHROMA_STEP;

/// What dav1d reports of one decoded plane.
struct DecodedPlane {
    Dav1dSequenceHeader  sequence {};
    Dav1dFrameType       frame_type {};
    Dav1dPixelLayout     layout {};
    int                  q_index = 0;   // the frame's base quantizer index (AV1 specification 5.9.12)
    std::vector<std::uint8_t> luma;   // SIDE × SIDE
    std::vector<std::uint8_t> cb, cr;   // CHROMA_SIDE × CHROMA_SIDE each, under 4:2:0; empty otherwise
};
/// A dav1d decoder, a data buffer and a picture, each released when its owner leaves scope, a
/// failed REQUIRE included.
struct Dav1dDecoder {
    Dav1dContext* context = nullptr;
    Dav1dDecoder() = default;
    Dav1dDecoder(const Dav1dDecoder&) = delete;
    Dav1dDecoder& operator=(const Dav1dDecoder&) = delete;
    ~Dav1dDecoder() { if (context) dav1d_close(&context); }
};
struct Dav1dBytes {
    Dav1dData data {};
    Dav1dBytes() = default;
    Dav1dBytes(const Dav1dBytes&) = delete;
    Dav1dBytes& operator=(const Dav1dBytes&) = delete;
    ~Dav1dBytes() { dav1d_data_unref(&data); }
};
struct Dav1dFrame {
    Dav1dPicture picture {};
    Dav1dFrame() = default;
    Dav1dFrame(const Dav1dFrame&) = delete;
    Dav1dFrame& operator=(const Dav1dFrame&) = delete;
    ~Dav1dFrame() { dav1d_picture_unref(&picture); }
};
/// @p side rows of @p width bytes from @p data at @p stride, packed.
inline std::vector<std::uint8_t> rows_of(const void* data, std::ptrdiff_t stride, std::size_t width, std::size_t side)
{
    std::vector<std::uint8_t> out;
    out.reserve(width * side);
    for (std::size_t y = 0; y < side; ++y) {
        const auto* row = static_cast<const std::uint8_t*>(data) + std::ptrdiff_t(y) * stride;
        out.insert(out.end(), row, row + width);
    }
    return out;
}
/// @p picture's headers, luma and, under 4:2:0, its chroma.
inline DecodedPlane plane_of(const Dav1dPicture& picture)
{
    DecodedPlane plane {.sequence = *picture.seq_hdr, .frame_type = picture.frame_hdr->frame_type, .layout = picture.p.layout,
                        .q_index = picture.frame_hdr->quant.yac};
    REQUIRE(picture.p.w == int(SIDE));
    REQUIRE(picture.p.h == int(SIDE));
    plane.luma = rows_of(picture.data[0], picture.stride[0], SIDE, SIDE);
    if (picture.p.layout == DAV1D_PIXEL_LAYOUT_I420) {
        plane.cb = rows_of(picture.data[1], picture.stride[1], CHROMA_SIDE, CHROMA_SIDE);
        plane.cr = rows_of(picture.data[2], picture.stride[1], CHROMA_SIDE, CHROMA_SIDE);
    }
    return plane;
}
/// Every plane dav1d decodes from @p stream, in order; one decoder thread, so planes come out as they go in.
inline std::vector<DecodedPlane> decode(std::span<const std::uint8_t> stream)
{
    Dav1dSettings settings;
    dav1d_default_settings(&settings);
    settings.n_threads = 1;
    settings.max_frame_delay = 1;
    Dav1dDecoder decoder;
    REQUIRE(dav1d_open(&decoder.context, &settings) == 0);
    Dav1dBytes bytes;
    std::uint8_t* const buffer = dav1d_data_create(&bytes.data, stream.size());
    REQUIRE(buffer != nullptr);   // dav1d_data_create returns null when it cannot allocate
    std::memcpy(buffer, stream.data(), stream.size());
    std::vector<DecodedPlane> planes;
    const auto take_pictures = [&decoder, &planes] {
        for (;;) {
            Dav1dFrame frame;
            const int got = dav1d_get_picture(decoder.context, &frame.picture);
            if (got == DAV1D_ERR(EAGAIN)) return;
            REQUIRE(got == 0);
            planes.push_back(plane_of(frame.picture));
        }
    };
    while (bytes.data.sz > 0) {
        const int sent = dav1d_send_data(decoder.context, &bytes.data);
        REQUIRE((sent == 0 || sent == DAV1D_ERR(EAGAIN)));
        take_pictures();
    }
    take_pictures();   // the frames still held
    return planes;
}
} // namespace dav1d_test
#endif /* IrisSlideTestDav1dSupport_hpp */
