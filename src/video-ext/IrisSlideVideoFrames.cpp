// Copyright (c) 2026 Aptix Bio
//
//  IrisSlideVideoFrames.cpp
//  RTM Decode_17
//
//  HTJ2K frames on the vulkan tier's device (IrisSlideVideoFrames.hpp). Each batch is recorded on its own Htj2kDevice
//  (IrisSlideVideoHtj2k.hpp), Iris-HTJ2K's ComputeDevice on one submission. prepare lays frames out with Iris-HTJ2K's
//  take_frames on the caller's thread; the decoder records a batch's three stages with record_frames, the copies of its
//  frames' pieces into the tile arena and of its code blocks' statuses into host memory, and submits it in one submission,
//  picking its outcome up from its fence later (pump), so batches in flight overlap the tiles' encode on the device's
//  thread.
//
#include "video-ext/IrisSlideVideoFrames.hpp"
#include "video-ext/IrisSlideVideoHtj2k.hpp"
#include "IrisSlideGeometry.hpp"   // RGB_BYTES
#include "IrisSlidePriv.hpp"   // codec_failure

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <deque>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace IrisSlide::VideoExt {
namespace {
namespace Htj2k = Iris::Htj2k;

// The planes one batch holds on the device: its frames' three int32_t planes, with the wavelet's scratch as large again,
// so about twice this in device-local memory: the 128 MiB every Vulkan device lets a storage buffer bind.
constexpr std::uint64_t PLANE_BYTES_MAX = std::uint64_t {128} << 20;

/// Throws naming @p what where @p result failed, inside the decoder, whose caller turns it into the batch's error.
void must (const Iris::Result& result, const char* what)
{
    if (result.failed()) throw std::runtime_error(std::string(what) + ": " + result.message);
}
} // namespace

struct FrameList;
/// A piece of a taken frame: the frame's place in its batch, and the piece's rectangle and slot.
struct BatchPiece {
    std::uint32_t frame = 0;
    ArenaPiece    piece;
};
/// One batch laid out for the device: Iris-HTJ2K's layout, the codestreams joined as the layout places them, its frames'
/// pieces, and the list's frame each taken frame is, in the order taken. The list it belongs to is set when the list is
/// queued.
struct PreparedBatch {
    Htj2k::FrameBatchLayout    layout;
    std::vector<std::byte>     codestreams;
    std::vector<BatchPiece>    pieces;
    std::vector<std::size_t>   frames;
    std::shared_ptr<FrameList> list;
};

/// A list of frames on its way through the device: each frame's outcome so far, the batches still to complete, the first
/// error met, and the completion called once the last is in.
struct FrameList {
    std::vector<bool> decoded;
    std::size_t       batches_left = 0;
    std::string       error;
    FramesDone        done;
};

namespace {
/// The frames a batch holds and the batches on the GPU at once, as the removed open device's decode had them: on RMS2272
/// a batch of 32 matched 64 and beat 8 and 16 (measured 2026-12-13), and 16 batches in flight keep each short, so a
/// tile's NV12 pass, on the same compute queue, waits behind one small batch (32 at 16 against a frame row at 2: RMS2272
/// at --model none, 29.2 s to 26.2 s, 2026-12-18).
constexpr std::size_t FRAMES_MAX = 32;
constexpr std::size_t BATCHES_IN_FLIGHT = 16;
/// @p image moved from layout @p from to @p to, between copies: after the copies' @p written accesses and before their
/// @p read accesses.
void transition (const vkb::DispatchTable& vk, VkCommandBuffer command, VkImage image, VkImageLayout from, VkImageLayout to,
                 VkAccessFlags2 written, VkAccessFlags2 read)
{
    const VkImageMemoryBarrier2 barrier {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT,
                                         .srcAccessMask = written, .dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT, .dstAccessMask = read,
                                         .oldLayout = from, .newLayout = to, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                         .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = image,
                                         .subresourceRange = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .levelCount = 1,
                                                              .layerCount = VK_REMAINING_ARRAY_LAYERS}};
    const VkDependencyInfo dependency {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &barrier};
    vk.cmdPipelineBarrier2(command, &dependency);
}

/// The arena's bytes from @p piece's first to just past its last.
VkDeviceSize piece_end (const ArenaPiece& piece)
{
    return piece.arena_offset + VkDeviceSize {piece.height - 1} * piece.arena_pitch + VkDeviceSize {piece.width} * RGB_BYTES;
}
/// The CPU's writes to each piece's span of the arena made visible to the GPU, and the GPU's to the CPU.
void flush_pieces (const Buffer& arena, std::span<const BatchPiece> pieces)
{
    for (const BatchPiece& at : pieces) arena.flush(at.piece.arena_offset, piece_end(at.piece) - at.piece.arena_offset);
}
void invalidate_pieces (const Buffer& arena, std::span<const BatchPiece> pieces)
{
    for (const BatchPiece& at : pieces) arena.invalidate(at.piece.arena_offset, piece_end(at.piece) - at.piece.arena_offset);
}

/// A list's batch delivered: its frames' outcomes, or its error, and the list's completion called with all of them once its
/// last batch is in.
void deliver (FrameList& list, std::span<const std::size_t> frames, const std::vector<bool>& decoded, const std::string& error) noexcept
{
    for (std::size_t k = 0; k < frames.size() && k < decoded.size(); ++k) list.decoded[frames[k]] = decoded[k];
    if (!error.empty() && list.error.empty()) list.error = error;
    --list.batches_left;
    if (list.batches_left != 0) return;
    if (list.error.empty()) list.done(std::move(list.decoded), Iris::Result::success());
    else list.done({}, codec_failure(SlideError::ENCODER_FAILED, list.error));
}
} // namespace

struct FrameDecoder::Impl {
    /// One batch in flight: the adapter it is recorded on (its submission), the device's buffers it decodes in, and the
    /// host memory its code blocks' statuses come back to.
    struct Slot {
        std::unique_ptr<Htj2kDevice>          device;
        Htj2k::FrameRun<Htj2kDevice>          run;
        VideoExt::Buffer                      statuses;
        std::shared_ptr<PreparedBatch>        batch;   // in flight while set
        std::chrono::steady_clock::time_point submitted;
        // The batch's decoded frames as R8 texels, three a pixel, a layer a frame, which each piece is copied out of; made
        // as batches need it, with as many layers as the largest batch it served.
        Image                                 frames;
        VkExtent3D                            frames_extent {};
        std::uint32_t                         frames_layers = 0;
        // A batch that hung or lost the device: the GPU may still read the slot's buffers, so the slot is never used again.
        bool                                  is_lost = false;
    };

    Device::Impl&                              _vk;
    std::array<Slot, BATCHES_IN_FLIGHT>        _slots;
    Htj2k::FrameStages<Htj2kDevice>            _stages;   // made through the first slot's adapter, used by every slot's
    std::deque<std::shared_ptr<PreparedBatch>> _queued;
    explicit Impl (Device::Impl& vk) : _vk(vk)
    {
        for (Slot& slot : _slots) slot.device = std::make_unique<Htj2kDevice>(_vk, Htj2kDevice::DISPATCHES_MAX);
        Htj2kDevice& first = *_slots.front().device;
        first.begin();
        must(Htj2k::make_frame_stages(first, _stages), "Iris-HTJ2K's stages");
        first.submit();
        check(first.wait(FENCE_TIMEOUT_NS), "vkWaitForFences (Iris-HTJ2K's tables)");
        first.settle();
    }

    /// @p batch recorded into the free @p slot and submitted: its codestreams and code blocks uploaded, its three stages,
    /// the statuses copied back and its pieces copied into @p arena, whose bytes the CPU wrote before (the tiles whitened)
    /// are flushed first, and into @p resident, the arena's device-local copy the NV12 pass reads (RTM Encode_42).
    void start (Slot& slot, std::shared_ptr<PreparedBatch> batch, const Buffer& arena, const Buffer& resident)
    {
        must(Htj2k::grow_frame_run(*slot.device, slot.run, batch->layout), "the batch's buffers");
        Htj2k::FrameBufferSizes sizes;
        must(Htj2k::frame_buffer_sizes(batch->layout, sizes), "the batch's sizes");
        if (slot.statuses.bytes() < sizes.status)
            slot.statuses = VideoExt::Buffer(_vk._allocator.get(), sizes.status, VK_BUFFER_USAGE_TRANSFER_DST_BIT, Memory::HOST_RANDOM);
        Htj2kDevice& device = *slot.device;
        device.begin();
        must(device.write_buffer(*slot.run.codestream, 0, batch->codestreams), "the codestreams' upload");
        must(device.write_buffer(*slot.run.blocks, 0, std::as_bytes(std::span(batch->layout.blocks))), "the code blocks' upload");
        must(Htj2k::record_frames(device, _stages, slot.run, batch->layout), "the frames' stages");
        const vkb::DispatchTable& vk = _vk._table;
        const VkBufferCopy statuses {.srcOffset = 0, .dstOffset = 0, .size = sizes.status};
        vk.cmdCopyBuffer(device.command(), slot.run.status->get(), slot.statuses.get(), 1, &statuses);
        flush_pieces(arena, batch->pieces);
        scatter(slot, *batch, arena, resident);
        device.submit();
        slot.submitted = std::chrono::steady_clock::now();
        slot.batch = std::move(batch);
    }

    /// Each of @p batch's pieces copied into @p arena and @p resident: the batch's decoded frames copied into the slot's
    /// image, a layer a frame, and each piece copied out of it by one region a copy, whose rows are as far apart as the
    /// arena's slot's, where a buffer-to-buffer copy would need a region a pixel row (which held the GPU for most of the
    /// frames' decode on RMS2272, 2026-12-18).
    void scatter (Slot& slot, const PreparedBatch& batch, const Buffer& arena, const Buffer& resident)
    {
        const vkb::DispatchTable& vk = _vk._table;
        const VkCommandBuffer command = slot.device->command();
        // An image the device cannot make (wider than its maxImageDimension2D) fails the batch naming the call, and its
        // frames are decoded on the CPU.
        const VkExtent3D extent {.width = static_cast<std::uint32_t>(batch.layout.width * RGB_BYTES), .height = batch.layout.height, .depth = 1};
        const auto layers = static_cast<std::uint32_t>(batch.frames.size());
        if (slot.frames_layers < layers || slot.frames_extent.width != extent.width || slot.frames_extent.height != extent.height) {
            slot.frames = Image(_vk._allocator.get(), VkImageCreateInfo {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
                                                                         .format = VK_FORMAT_R8_UNORM, .extent = extent, .mipLevels = 1,
                                                                         .arrayLayers = layers,
                                                                         .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                                                                         .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT});
            slot.frames_extent = extent;
            slot.frames_layers = layers;
        }
        const VkImage image = slot.frames.get();
        transition(vk, command, image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_2_NONE, VK_ACCESS_2_TRANSFER_WRITE_BIT);
        const VkBufferImageCopy frames {.imageSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .layerCount = layers},
                                        .imageExtent = extent};
        vk.cmdCopyBufferToImage(command, slot.run.rgb->get(), image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &frames);
        transition(vk, command, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                   VK_ACCESS_2_TRANSFER_READ_BIT);
        std::vector<VkBufferImageCopy> pieces;
        for (const auto& [frame, piece] : batch.pieces)
            pieces.push_back({.bufferOffset = piece.arena_offset, .bufferRowLength = static_cast<std::uint32_t>(piece.arena_pitch),
                              .imageSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .baseArrayLayer = frame, .layerCount = 1},
                              .imageOffset = {.x = static_cast<std::int32_t>(piece.frame_x * RGB_BYTES), .y = static_cast<std::int32_t>(piece.frame_y)},
                              .imageExtent = {.width = static_cast<std::uint32_t>(piece.width * RGB_BYTES), .height = piece.height, .depth = 1}});
        if (pieces.empty()) return;
        const auto count = static_cast<std::uint32_t>(pieces.size());
        vk.cmdCopyImageToBuffer(command, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, arena.get(), count, pieces.data());
        vk.cmdCopyImageToBuffer(command, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, resident.get(), count, pieces.data());
    }

    /// The slot's completed batch delivered to its list: each taken frame decoded where its every code block was.
    void retire (Slot& slot, const Buffer& arena) noexcept
    {
        std::shared_ptr<PreparedBatch> batch = std::move(slot.batch);
        std::vector<bool> decoded(batch->frames.size(), false);
        std::string error;
        try {
            slot.device->settle();
            slot.statuses.invalidate(0, batch->layout.blocks.size() * Htj2k::WORD_BYTES);
            invalidate_pieces(arena, batch->pieces);
            const std::span<const std::uint32_t> blocks(reinterpret_cast<const std::uint32_t*>(slot.statuses.mapped()), batch->layout.blocks.size());
            for (std::size_t k = 0; k < batch->frames.size(); ++k) {
                bool is_decoded = false;
                must(Htj2k::is_frame_decoded(batch->layout, k, blocks, is_decoded), "a frame's statuses");
                decoded[k] = is_decoded;
            }
        } catch (const std::exception& failure) {
            error = std::string("Vulkan: ") + failure.what();
        }
        deliver(*batch->list, batch->frames, decoded, error);
    }

    /// A batch that failed before its submission: its list given the error, and its slot made free again.
    void fail (Slot& slot, std::shared_ptr<PreparedBatch> batch, const std::exception& failure) noexcept
    {
        std::string error = std::string("Vulkan: ") + failure.what();
        try {
            slot.batch.reset();
            slot.device->settle();   // the next batch's begin resets what this one recorded
        } catch (const std::exception& reset) {   // reported with the batch's own error, which its list carries
            error += std::string("; then ") + reset.what();
        }
        deliver(*batch->list, {}, {}, error);
    }

    /// A submitted batch that hung or lost the device: its list given @p why, and its slot left out from then on.
    void lose (Slot& slot, const std::string& why) noexcept
    {
        const std::shared_ptr<PreparedBatch> batch = std::move(slot.batch);
        slot.is_lost = true;
        deliver(*batch->list, {}, {}, "Vulkan: " + why);
    }

    void abandon (const std::string& error) noexcept
    {
        while (!_queued.empty()) {
            const std::shared_ptr<PreparedBatch> batch = std::move(_queued.front());
            _queued.pop_front();
            deliver(*batch->list, {}, {}, error);
        }
    }

    void pump (const Buffer& arena, const Buffer& resident) noexcept
    {
        for (Slot& slot : _slots) {
            if (!slot.batch) continue;
            const VkResult status = slot.device->wait(0);
            if (status == VK_TIMEOUT) continue;
            if (status == VK_SUCCESS) retire(slot, arena);
            else lose(slot, "vkWaitForFences: VkResult " + std::to_string(int(status)));
        }
        if (std::ranges::all_of(_slots, [](const Slot& slot) { return slot.is_lost; })) {   // no slot left to submit into
            abandon("every slot of the device's frame decode was lost to a hung batch");
            return;
        }
        for (Slot& slot : _slots) {
            if (slot.batch || slot.is_lost || _queued.empty()) continue;
            std::shared_ptr<PreparedBatch> batch = std::move(_queued.front());
            _queued.pop_front();
            try {
                start(slot, batch, arena, resident);
            } catch (const std::exception& failure) {
                fail(slot, batch, failure);
            }
        }
    }
};

FrameDecoder::FrameDecoder (Device::Impl& device) : _impl(std::make_unique<Impl>(device)) {}
FrameDecoder::~FrameDecoder () = default;

PreparedFrames FrameDecoder::prepare (std::uint32_t columns, std::uint32_t rows, std::span<const ArenaFrame> frames)
{
    // Batch after batch, each of the first FRAMES_MAX frames still offered that take_frames lays out within
    // PLANE_BYTES_MAX, until a batch takes none: what is left (a frame the stages do not decode, or of another shape) stays the CPU's.
    PreparedFrames prepared {.frames = frames.size()};
    std::vector<std::size_t> offered(frames.size());
    for (std::size_t at = 0; at < offered.size(); ++at) offered[at] = at;
    while (!offered.empty()) {
        std::vector<std::span<const std::uint8_t>> codestreams;
        for (std::size_t at = 0; at < offered.size() && at < FRAMES_MAX; ++at) codestreams.push_back(frames[offered[at]].codestream);
        // take_frames takes only frames of the batch's shape, which its caller sets: the source's frame size.
        auto batch = std::make_shared<PreparedBatch>(PreparedBatch {.layout = {.width = columns, .height = rows}});
        std::vector<std::span<const std::uint8_t>> taken;
        must(Htj2k::take_frames(batch->layout, codestreams, PLANE_BYTES_MAX, taken), "the frames' batch");
        if (batch->layout.taken.empty()) break;
        batch->codestreams.resize(batch->layout.codestream_bytes);
        std::vector<bool> is_taken(offered.size(), false);
        for (std::size_t k = 0; k < batch->layout.taken.size(); ++k) {
            const std::size_t frame = offered[batch->layout.taken[k]];
            is_taken[batch->layout.taken[k]] = true;
            batch->frames.push_back(frame);
            std::memcpy(batch->codestreams.data() + batch->layout.offsets[k], frames[frame].codestream.data(), frames[frame].codestream.size());
            for (const ArenaPiece& piece : frames[frame].pieces) batch->pieces.push_back({.frame = static_cast<std::uint32_t>(k), .piece = piece});
        }
        prepared.batches.push_back(std::move(batch));
        std::vector<std::size_t> rest;
        for (std::size_t at = 0; at < offered.size(); ++at)
            if (!is_taken[at]) rest.push_back(offered[at]);
        offered = std::move(rest);
    }
    return prepared;
}

void FrameDecoder::enqueue (PreparedFrames frames, FramesDone done)
{
    if (frames.batches.empty()) {   // no frame the stages take: every one the CPU's
        done(std::vector<bool>(frames.frames, false), Iris::Result::success());
        return;
    }
    auto list = std::make_shared<FrameList>(FrameList {.decoded = std::vector<bool>(frames.frames, false),
                                                       .batches_left = frames.batches.size(), .done = std::move(done)});
    for (std::shared_ptr<PreparedBatch>& batch : frames.batches) {
        batch->list = list;
        _impl->_queued.push_back(std::move(batch));
    }
}

void FrameDecoder::pump (const Buffer& arena, const Buffer& resident) noexcept
{
    _impl->pump(arena, resident);
}

bool FrameDecoder::is_busy () const noexcept
{
    if (!_impl->_queued.empty()) return true;
    return std::ranges::any_of(_impl->_slots, [](const Impl::Slot& slot) { return slot.batch != nullptr; });
}

void FrameDecoder::wait (const Buffer& arena, const Buffer& resident, std::uint64_t nanoseconds) noexcept
{
    Impl::Slot* oldest = nullptr;
    for (Impl::Slot& slot : _impl->_slots)
        if (slot.batch && (!oldest || slot.submitted < oldest->submitted)) oldest = &slot;
    if (oldest) {
        const VkResult waited = oldest->device->wait(nanoseconds);
        const auto in_flight = std::chrono::steady_clock::now() - oldest->submitted;
        if (waited == VK_TIMEOUT && in_flight > std::chrono::nanoseconds(FENCE_TIMEOUT_NS))
            _impl->lose(*oldest, "a batch of frames not decoded in a minute: the device is hung");
    }
    _impl->pump(arena, resident);
}
} // namespace IrisSlide::VideoExt
