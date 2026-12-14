//
//  IrisSlideGpuFrames.hpp
//  RTM Encode_36
//  Iris
//
//  The open build's HTJ2K frame decode on its own device (IrisSlideGpuDevice.hpp): Iris-HTJ2K's three stages
//  (the HT cleanup pass, the inverse 5/3 wavelet, the inverse colour transform), each frame equal byte for byte to the
//  CPU's decode. A worker lays its batch out (Iris-HTJ2K's take_frames) and hands it to the decode's own thread, which
//  keeps its batches on the GPU in runs of buffers and mapped host memory, made as batches need them and freed with the
//  decoder at the encode's end, and calls each batch's completion from there; no worker waits on the device (decided
//  2026-12-13 by the maintainer). A frame the stages do not take (outside the subset Iris-HTJ2K decodes, or a block the
//  GPU refuses) is left for the caller's CPU decode.
//
#ifndef IrisSlideGpuFrames_hpp
#define IrisSlideGpuFrames_hpp

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <vector>

#include "IrisSlideDeviceHooks.hpp"

namespace IrisSlide {
class GpuDevice_t;

/// RTM Encode_36: a batch of HTJ2K source frames for a GPU decode, each `columns` x `rows`, `codestreams` each
/// frame's codestream. The spans stay valid until the completion is called; the struct itself only during the call.
struct FrameBatch {
    std::uint32_t                                  columns = 0;
    std::uint32_t                                  rows = 0;
    std::span<const std::span<const std::uint8_t>> codestreams;
};
/// What a batch's decode hands back: a frame each, its pixels (interleaved RGB8, columns x rows x 3 bytes) where the
/// device decoded it, and empty where it did not (a part of HTJ2K the GPU stages do not decode), which the caller
/// decodes on the CPU. The pixels lie where the decode read them back, so no one copies them before the caller does,
/// and stay valid while the caller keeps `holder`.
struct DecodedFrames {
    std::shared_ptr<const void>                holder;
    std::vector<std::span<const std::uint8_t>> frames;
};
/// A frame batch's completion: called once, from any thread, before the decode returns or after, the Result first; a
/// failure means the device decoded no frame of the batch.
using FramesDecoded = std::function<void(Result result, DecodedFrames decoded)>;
/// A GPU decode of HTJ2K frames: `decode` hands a batch of at most `frames_max` frames over and returns, called on the
/// encoder's workers, several at once. An empty `decode` decodes nothing.
struct FrameDecoder {
    std::function<void(const FrameBatch& batch, FramesDecoded on_decoded)> decode = nullptr;
    std::uint32_t                                                          frames_max = 0;
};


/// The HTJ2K frame decode on @p device, its decode thread started; the thread ends, every batch handed over completed
/// first, when the last copy of the decoder is let go. Throws std::exception naming what the device refused.
FrameDecoder gpu_frame_decoder (std::shared_ptr<GpuDevice_t> device);
} // namespace IrisSlide
#endif /* IrisSlideGpuFrames_hpp */
