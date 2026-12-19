// Copyright (c) 2026 Aptix Bio
//
//  IrisSlideVideoFrames.hpp
//  RTM Decode_17
//
//  HTJ2K source frames decoded on the vulkan tier's device (OpenGpuVulkan_48.8, ARCHITECTURE D49): Iris-HTJ2K brings its
//  GPU stages (its HT cleanup, inverse 5/3 wavelet and inverse color shaders and their recording), and this unit brings
//  the device they record on, through an adapter of Iris-HTJ2K's ComputeDevice concept over the device src/video-ext/
//  makes. A batch's codestreams go up once; its frames are decoded into device-local memory, and each frame's pieces are
//  copied by the GPU, through an image of the batch's frames, straight into the tile arena's slots twice: into the host
//  memory the model and the CPU's pyramid read, so the decoded pixels come down once and the CPU copies none of them, and into the arena's device-local copy,
//  which the tier's NV12 pass reads, so they do not cross PCIe again for the encode (RTM Encode_42).
//
//  The work is split so the device's thread only records and submits: prepare lays a list of frames out into batches
//  (Iris-HTJ2K's take_frames, the codestreams joined, the copies into the arena), on whichever thread calls it; the
//  decoder, on the device's one thread (IrisSlideVideoAv1Tiles.cpp's), keeps BATCHES_IN_FLIGHT batches on the compute
//  queue at once, each with its own command buffer, fence and buffers, and delivers a list's outcome once all its batches
//  have completed, so the decode overlaps the tiles' encode on the same thread.
//
#ifndef IrisSlideVideoFrames_hpp
#define IrisSlideVideoFrames_hpp
#include "video-ext/IrisSlideVideoAv1Tiles.hpp"
#include "video-ext/IrisSlideVideoDevicePriv.hpp"

#include <memory>
#include <span>
#include <string>
#include <vector>

namespace IrisSlide::VideoExt {
/// A list of frames laid out for the device (FrameDecoder::prepare): its batches, each opaque outside this unit, and how
/// many frames it holds. A frame no batch takes is left for the CPU.
struct PreparedBatch;
struct PreparedFrames {
    std::vector<std::shared_ptr<PreparedBatch>> batches;
    std::size_t                                 frames = 0;
};

class FrameDecoder {
public:
    /// Iris-HTJ2K's stages made on @p device, their pipelines and tables, and the batches' slots; throws
    /// std::runtime_error naming a failure.
    explicit FrameDecoder (Device::Impl& device);
    /// Pre: no batch in flight (the owner has waited for the device to be idle).
    ~FrameDecoder ();
    FrameDecoder (const FrameDecoder&) = delete;
    FrameDecoder& operator= (const FrameDecoder&) = delete;
    /// On any thread: @p frames, each @p columns x @p rows pixels, laid out into batches of the frames Iris-HTJ2K's stages
    /// take, their codestreams copied, so @p frames' codestreams may go once it returns. Throws std::runtime_error naming
    /// a failure (memory the layout could not take).
    static PreparedFrames prepare (std::uint32_t columns, std::uint32_t rows, std::span<const ArenaFrame> frames);
    /// On the device's thread: @p frames queued; @p done is called once, from pump or wait, with each frame's outcome.
    void enqueue (PreparedFrames frames, FramesDone done);
    /// Delivers each batch whose submission has completed, calling a list's completion once its last batch is in, and
    /// submits queued batches into the free slots, every piece copied into @p arena and into @p resident, the arena's
    /// device-local copy; never waits on the GPU.
    void pump (const Buffer& arena, const Buffer& resident) noexcept;
    /// Whether a batch is queued or in flight.
    bool is_busy () const noexcept;
    /// Waits at most @p nanoseconds for the batch in flight longest, then pumps; a batch in flight past a minute fails its
    /// list, the device being hung.
    void wait (const Buffer& arena, const Buffer& resident, std::uint64_t nanoseconds) noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> _impl;
};
} // namespace IrisSlide::VideoExt
#endif /* IrisSlideVideoFrames_hpp */
