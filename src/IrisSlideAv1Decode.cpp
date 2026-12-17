// Copyright (c) 2026 Aptix Bio
//
//
//  IrisSlideAv1Decode.cpp
//  Iris
//
#include "IrisSlideAv1Decode.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <memory>
#include <stdexcept>
#include <string>

#include <dav1d/dav1d.h>


// RTM Decode_09

namespace IrisSlide {
namespace {
constexpr int BIT_DEPTH = 8;
constexpr int FULL_RANGE = 1;   // dav1d's color_range for full range

constexpr std::size_t CHROMA_STEP = 2;   // 4:2:0: a chroma sample covers 2 x 2 pixels

/// Where red, green and blue sit in a pixel of a format, and its bytes per pixel.
struct Layout { std::size_t channels, red, green, blue; };
Layout layout_of (Iris::Format format)
{
    switch (format) {
        case Iris::FORMAT_R8G8B8:
        case Iris::FORMAT_R8G8B8A8: return {bytes_per_pixel(format), 0, 1, 2};
        case Iris::FORMAT_B8G8R8:
        case Iris::FORMAT_B8G8R8A8: return {bytes_per_pixel(format), 2, 1, 0};
        case Iris::FORMAT_UNDEFINED: break;
    }
    throw std::runtime_error("AV1 tile: pixel format " + std::to_string(int(format)) + " is not an 8-bit RGB or RGBA layout");
}

/// A dav1d decoder on the calling thread, for one stream, so nothing of one tile reaches the next
/// (opening and closing one took 3.3 us, macOS arm64, 2026-11-28; whether keeping one per thread
/// is faster is HandleReuse_18.2's to measure).
class Decoder {
    Dav1dContext* _context = nullptr;
public:
    /// @p length: the tile length, the largest frame the stream may hold.
    explicit Decoder (std::uint32_t length)
    {
        Dav1dSettings settings;
        dav1d_default_settings(&settings);
        settings.n_threads = 1;            // the caller owns the threads; a frame comes out as it goes in
        settings.max_frame_delay = 1;
        // A stream cannot ask for a larger frame's memory. The length is at least 1, since IFE reads a
        // stored TILE_LENGTH of 0 as its default, and dav1d would read a limit of 0 as no limit.
        settings.frame_size_limit = length * length;
        settings.logger.callback = nullptr;                  // a failure is thrown; nothing is printed
        const int opened = dav1d_open(&_context, &settings);
        if (opened != 0) throw std::runtime_error("AV1 tile: dav1d did not open (" + std::to_string(opened) + ")");
    }
    Decoder (const Decoder&) = delete;
    Decoder& operator= (const Decoder&) = delete;
    ~Decoder () { dav1d_close(&_context); }
    Dav1dContext* context () const noexcept { return _context; }
};
struct Stream {
    Dav1dData data {};
    Stream () = default;
    Stream (const Stream&) = delete;
    Stream& operator= (const Stream&) = delete;
    ~Stream () { dav1d_data_unref(&data); }
};
struct Picture {
    Dav1dPicture picture {};
    Picture () = default;
    Picture (const Picture&) = delete;
    Picture& operator= (const Picture&) = delete;
    ~Picture () { dav1d_picture_unref(&picture); }
};

/// Refuses a frame that is not what D22 writes, naming what it is.
void check_frame (const Dav1dPicture& picture, std::uint32_t length)
{
    const std::string size = std::to_string(picture.p.w) + " x " + std::to_string(picture.p.h);
    if (picture.p.w != int(length) || picture.p.h != int(length))
        throw std::runtime_error("AV1 tile: a frame of " + size + " where the tile length is " + std::to_string(length));
    if (picture.p.layout != DAV1D_PIXEL_LAYOUT_I420 || picture.p.bpc != BIT_DEPTH)
        throw std::runtime_error("AV1 tile: " + std::to_string(picture.p.bpc) + "-bit, dav1d pixel layout " +
                                 std::to_string(int(picture.p.layout)) + ", where 8-bit 4:2:0 is read");
    if (picture.seq_hdr->mtrx != DAV1D_MC_BT601 || picture.seq_hdr->color_range != FULL_RANGE)
        throw std::runtime_error("AV1 tile: matrix coefficients " + std::to_string(int(picture.seq_hdr->mtrx)) + ", color range " +
                                 std::to_string(int(picture.seq_hdr->color_range)) + ", where BT.601 (" + std::to_string(int(DAV1D_MC_BT601)) +
                                 ") at full range (" + std::to_string(FULL_RANGE) + ") is read");
}

void convert (const Dav1dPicture& picture, std::uint32_t length, const Layout& layout, std::uint8_t* out) noexcept
{
    // Pre: check_frame passed @p picture; @p out holds length x length pixels of @p layout.
    const auto* luma = static_cast<const std::uint8_t*>(picture.data[0]);
    const auto* blue = static_cast<const std::uint8_t*>(picture.data[1]);
    const auto* red  = static_cast<const std::uint8_t*>(picture.data[2]);
    for (std::size_t y = 0; y < length; ++y) {
        const std::uint8_t* row = luma + std::ptrdiff_t(y) * picture.stride[0];
        const std::ptrdiff_t chroma = std::ptrdiff_t(y / CHROMA_STEP) * picture.stride[1];
        for (std::size_t x = 0; x < length; ++x, out += layout.channels) {
            const std::ptrdiff_t at = chroma + std::ptrdiff_t(x / CHROMA_STEP);
            const std::array<std::uint8_t, RGB_BYTES> rgb = rgb_of_ycbcr(row[x], blue[at], red[at]);
            if (layout.channels == RGBA_BYTES) out[RGB_BYTES] = ALPHA_OPAQUE;
            out[layout.red]   = rgb[0];
            out[layout.green] = rgb[1];
            out[layout.blue]  = rgb[2];
        }
    }
}
} // namespace

void decode_av1_tile (std::span<const std::uint8_t> stream, std::uint16_t plane, std::uint32_t length,
                      Iris::Format format, std::span<std::uint8_t> pixels)
{
    // Pre: none; every argument is checked here before dav1d sees the stream.
    const Layout layout = layout_of(format);
    const std::size_t needed = std::size_t{length} * length * layout.channels;
    if (pixels.size() < needed)
        throw std::runtime_error("AV1 tile: " + std::to_string(pixels.size()) + " bytes were given for the " + std::to_string(needed) + " it decodes to");
    if (stream.empty()) throw std::runtime_error("AV1 tile: the stream is empty");

    // HandleReuse_18.2: one decoder a thread, flushed between streams, in place of one opened a tile: 16 threads
    // opening and closing one a tile wait on each other for the memory it maps and frees (2026-12-13, Windows).
    thread_local std::unique_ptr<Decoder> reused;
    thread_local std::uint32_t reused_length = 0;
    if (!reused || reused_length != length) {
        reused = std::make_unique<Decoder>(length);
        reused_length = length;
    } else {
        dav1d_flush(reused->context());
    }
    const Decoder& decoder = *reused;
    Stream use;
    const int wrapped = dav1d_data_wrap(&use.data, stream.data(), stream.size(), [](const std::uint8_t*, void*) {}, nullptr);   // the caller keeps its bytes
    if (wrapped != 0) throw std::runtime_error("AV1 tile: dav1d did not take the stream (" + std::to_string(wrapped) + ")");
    for (std::uint32_t frames = 0;;) {
        if (use.data.sz > 0) {
            const int sent = dav1d_send_data(decoder.context(), &use.data);
            if (sent != 0 && sent != DAV1D_ERR(EAGAIN))
                throw std::runtime_error("AV1 tile: dav1d refused the stream at frame " + std::to_string(frames) + " (" + std::to_string(sent) + ")");
        }
        Picture decoded;
        const int got = dav1d_get_picture(decoder.context(), &decoded.picture);
        if (got == DAV1D_ERR(EAGAIN) && use.data.sz > 0) continue;
        if (got == DAV1D_ERR(EAGAIN))
            throw std::runtime_error("AV1 tile: plane " + std::to_string(plane) + " was asked of a stream of " + std::to_string(frames) + " frames");
        if (got != 0)
            throw std::runtime_error("AV1 tile: dav1d failed at frame " + std::to_string(frames) + " (" + std::to_string(got) + ")");
        check_frame(decoded.picture, length);
        if (frames == plane) return convert(decoded.picture, length, layout, pixels.data());
        ++frames;
    }
}
} // namespace IrisSlide
