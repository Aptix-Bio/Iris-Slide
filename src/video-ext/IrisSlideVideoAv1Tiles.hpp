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
#include "IrisCore.hpp"   // Iris::Buffer and Iris::Result, which the completions carry

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <vector>

namespace IrisSlide::VideoExt {
/// A tile's encode: its stream, a whole AV1 temporal unit, its reconstruction, the picture the encode reconstructed in NV12
/// (the luma plane, then blue and red difference interleaved; RTM Encode_45), and a success; or neither and the failure
/// met, in Iris::Domain::IRIS_SLIDE with SlideError::ENCODER_FAILED, its message naming the cause.
using Av1TileDone = std::function<void(Iris::Buffer stream, Iris::Buffer reconstruction, Iris::Result result)>;
/// RTM Encode_42: which copy of the tile arena the GPU reads a tile from. HOST is the arena the CPU sees, read across PCIe;
/// DEVICE is its device-local copy, which only decode_frames writes, so it holds a tile only where every pixel of it came
/// from frames the device decoded.
enum class TileResidence : std::uint8_t { HOST, DEVICE };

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
/// decode on the CPU), and a success; or no frame decoded and the failure met, as Av1TileDone's.
using FramesDone = std::function<void(std::vector<bool> decoded, Iris::Result result)>;

class Av1Tiles {
public:
    /// AV1 tiles RECUT_TILE a side on the first device that encodes AV1, with a tile arena of @p arena_bytes. Throws VideoUnavailable naming what is missing (IrisSlideVideoDevice.hpp's refusals, or an
    /// encoder that refuses the tile's size, offers no constant q-index or takes no NV12 picture), so the encoder passes
    /// to libaom; any other failure throws std::runtime_error naming it.
    explicit Av1Tiles (std::size_t arena_bytes);
    /// Waits for the tiles in flight, whose completions are called first, and for the device to be idle.
    ~Av1Tiles ();
    Av1Tiles (const Av1Tiles&) = delete;
    Av1Tiles& operator= (const Av1Tiles&) = delete;
    /// The tile arena: host memory, mapped for the encoder's life, that the GPU reads tiles from in place.
    std::span<std::uint8_t> arena () const noexcept;
    /// The tile at byte @p offset of the arena, in @p format (FORMAT_R8G8B8, the arena's slots), read from @p residence's copy of the arena and encoded at
    /// q-index @p qindex (0 to 255, clamped to the device's range); its bytes stay as they are until @p done is called.
    /// Throws std::invalid_argument for a tile that is not wholly in the arena or not word-aligned, or read from the
    /// device's copy where the build decodes no frames.
    void encode_arena (std::size_t offset, Iris::Format format, std::uint32_t qindex, TileResidence residence, Av1TileDone done);
    /// The tile @p pixels, in @p format (FORMAT_R8G8B8 or FORMAT_R8G8B8A8, the alpha ignored), copied into an Iris::Buffer and encoded at q-index @p qindex. Throws
    /// std::invalid_argument for pixels that are not a tile's or a format the shader does not read, and std::runtime_error where the copy is not allocated.
    void encode_pixels (std::span<const std::uint8_t> pixels, Iris::Format format, std::uint32_t qindex, Av1TileDone done);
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
