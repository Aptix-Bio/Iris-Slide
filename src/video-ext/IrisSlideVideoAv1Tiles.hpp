// Copyright (c) 2026 Aptix Bio
//
//  IrisSlideVideoAv1Tiles.hpp
//  RTM Encode_40, Encode_42, Decode_17
//
//  One-plane AV1 tiles through Vulkan video (VideoExtAv1Tiles_48.10, ZeroCopyTiles_48.13; ARCHITECTURE D22, D49). A
//  tile is read where it lies: a base tile in the encoder's tile arena, which is host memory of the device's that the
//  GPU reads in place, or a tile above the base copied once into an upload buffer. A compute shader turns its RGB into
//  NV12 on the GPU (rgb_to_nv12.comp), the GPU copies that into the encode's source picture, and the encode writes the
//  frame into host memory the CPU reads once. Each tile is a temporal unit in D22's form: a temporal delimiter, the full
//  still-picture sequence header (still_picture 1, reduced_still_picture_header 0), 8-bit 4:2:0, BT.601 at full range,
//  and one key frame at a constant q-index.
//
//  The same device decodes HTJ2K source frames into the arena (decode_frames, OpenGpuVulkan_48.8): Iris-HTJ2K's GPU stages
//  run on it, and the GPU copies each decoded frame's pieces into the base tiles' slots, where the encode then reads them.
//
//  Threads: encode_arena, encode_pixels and decode_frames may be called from any thread, several at once; each pushes its
//  work on Iris::FIFO::Queue and returns. One thread of the encoder's own owns every Vulkan object, waits only on its own
//  fences, and calls each completion once, from that thread.
//
#ifndef IrisSlideVideoAv1Tiles_hpp
#define IrisSlideVideoAv1Tiles_hpp
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace IrisSlide::VideoExt {
/// A tile's encode: its stream, a whole AV1 temporal unit, or the error met, with no stream.
using Av1TileDone = std::function<void(std::vector<std::uint8_t> stream, std::string error)>;
/// How a tile's pixels lie, each value its bytes a pixel: R, G, B (the arena's slots) or R, G, B, A (the pyramid's tiles,
/// the alpha ignored).
enum class PixelLayout : std::uint8_t { RGB = 3, RGBA = 4 };

/// RTM Decode_17: a rectangle of a decoded frame, @p width x @p height pixels from (@p frame_x, @p frame_y), and where it
/// lands in the tile arena: its first pixel's byte, and the bytes from one of its rows to the next (RGB, 3 bytes a pixel).
struct ArenaPiece {
    std::uint32_t frame_x = 0, frame_y = 0, width = 0, height = 0;
    std::size_t   arena_offset = 0, arena_pitch = 0;
};
/// An HTJ2K frame to decode into the arena: its codestream, which stays as it is until the completion, and its pieces.
struct ArenaFrame {
    std::span<const std::uint8_t> codestream;
    std::vector<ArenaPiece>       pieces;
};
/// A batch of frames' decode: for each frame, whether its pieces hold its decode (a frame left undecoded is its caller's to
/// decode on the CPU), or the error met, with no frame decoded.
using FramesDone = std::function<void(std::vector<bool> decoded, std::string error)>;

class Av1Tiles {
public:
    /// AV1 tiles @p tile_length a side (a multiple of 32) on the first device that encodes AV1, with a tile arena of
    /// @p arena_bytes. Throws VideoUnavailable naming what is missing (IrisSlideVideoDevice.hpp's refusals, or an
    /// encoder that refuses the tile's size, offers no constant q-index or takes no NV12 picture), so the encoder passes
    /// to libaom; any other failure throws std::runtime_error naming it.
    Av1Tiles (std::uint32_t tile_length, std::size_t arena_bytes);
    /// Waits for the tiles in flight, whose completions are called first, and for the device to be idle.
    ~Av1Tiles ();
    Av1Tiles (const Av1Tiles&) = delete;
    Av1Tiles& operator= (const Av1Tiles&) = delete;
    /// The tile arena: host memory, mapped for the encoder's life, that the GPU reads tiles from in place.
    std::span<std::uint8_t> arena () const noexcept;
    /// The tile at byte @p offset of the arena, in @p layout, encoded at q-index @p qindex (0 to 255, clamped to the
    /// device's range); its bytes stay as they are until @p done is called. Throws std::invalid_argument for a tile
    /// that is not wholly in the arena or not word-aligned.
    void encode_arena (std::size_t offset, PixelLayout layout, std::uint32_t qindex, Av1TileDone done);
    /// The tile @p pixels, in @p layout, copied and encoded at q-index @p qindex. Throws std::invalid_argument for
    /// pixels that are not a tile's.
    void encode_pixels (std::span<const std::uint8_t> pixels, PixelLayout layout, std::uint32_t qindex, Av1TileDone done);
    /// RTM Decode_17: whether this build decodes HTJ2K frames on the device (Iris-HTJ2K's GPU stages built in).
    bool decodes_frames () const noexcept;
    /// @p frames, each @p columns x @p rows pixels, decoded on the device's compute queue into the arena's pieces they
    /// name, on the encoder's thread between its tiles; @p done is called once, from that thread. Throws
    /// std::invalid_argument for a piece not wholly in the arena or outside its frame, or where the build decodes no
    /// frames.
    void decode_frames (std::uint32_t columns, std::uint32_t rows, std::vector<ArenaFrame> frames, FramesDone done);
private:
    struct Impl;
    std::unique_ptr<Impl> _impl;
};
} // namespace IrisSlide::VideoExt
#endif /* IrisSlideVideoAv1Tiles_hpp */
