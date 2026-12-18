// Copyright (c) 2026 Aptix Bio
//
//  IrisSlideVideoFrames.cpp
//  RTM Decode_17
//
//  HTJ2K frames on the vulkan tier's device (IrisSlideVideoFrames.hpp). Iris-HTJ2K's ComputeDevice concept is met by
//  Htj2kDevice below: its buffers are VMA's, its pipelines bind their buffers from Iris-HTJ2K's FIRST_BUFFER_BINDING, and
//  each write and dispatch is recorded into its slot's command buffer, a memory barrier after each, so a stage sees what the
//  one before it wrote. prepare lays frames out with Iris-HTJ2K's take_frames on the caller's thread; the decoder records a
//  batch's three stages with record_frames, the copies of its pieces into the tile arena and of its code blocks' statuses
//  into host memory, and submits it in one submission, picking its outcome up from its fence later (pump), so batches in
//  flight overlap the tiles' encode on the device's thread.
//
#include "video-ext/IrisSlideVideoFrames.hpp"
#include <IrisHtj2kDevice.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <deque>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace IrisSlide::VideoExt {
namespace {
namespace Htj2k = Iris::Htj2k;

// A batch not decoded in a minute is a hung device: its frames fail by name in place of hanging the encode.
constexpr std::uint64_t FENCE_TIMEOUT_NS = 60'000'000'000ULL;
// The planes one batch holds on the device: its frames' three int32_t planes, with the wavelet's scratch as large again,
// so about twice this in device-local memory (to measure against the batch's speed, OpenGpuSpeed_48.7).
constexpr std::uint64_t PLANE_BYTES_MAX = std::uint64_t {128} << 20;
constexpr std::size_t RGB_BYTES = 3;
// The dispatches one batch records, each taking one descriptor set: the HT cleanup, two lifting passes a wavelet level,
// and the inverse color transform.
constexpr std::uint32_t DISPATCHES_MAX = 1 + Htj2k::LIFTING_PASSES * Iris::SIMD::WAVELET_LEVELS_MAX + 1;
constexpr VkBufferUsageFlags STAGE_BUFFER_USAGE =
    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;

Iris::Result refusal (const std::string& why)
{
    return Iris::Result::failure(Iris::Domain::IRIS_HEADERS, Iris::HeadersError::SIMD_INVALID_ARGUMENT, "Vulkan: " + why);
}
/// A device call that failed: the stage's buffers or pipelines could not be made or recorded.
Iris::Result device_failure (const std::exception& error)
{
    return Iris::Result::failure(Iris::Domain::IRIS_HEADERS, Iris::HeadersError::SIMD_ALLOCATION_FAILED, std::string("Vulkan: ") + error.what());
}
/// Throws naming @p what where @p result failed, inside the decoder, whose caller turns it into the batch's error.
void must (const Iris::Result& result, const char* what)
{
    if (result.failed()) throw std::runtime_error(std::string(what) + ": " + result.message);
}

/// Every write of @p src_stage's @p src_access made visible to @p dst_stage's @p dst_access.
void barrier (const vkb::DispatchTable& vk, VkCommandBuffer command, VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access,
              VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access)
{
    const VkMemoryBarrier2 memory {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = src_stage, .srcAccessMask = src_access,
                                   .dstStageMask = dst_stage, .dstAccessMask = dst_access};
    const VkDependencyInfo dependency {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &memory};
    vk.cmdPipelineBarrier2(command, &dependency);
}
// What a stage's next command reads: the next stage's buffers, or the copies out of them.
constexpr VkPipelineStageFlags2 NEXT_STAGES = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_COPY_BIT;
constexpr VkAccessFlags2 NEXT_ACCESS = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT |
                                       VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT;

/// Iris-HTJ2K's ComputeDevice on the device src/video-ext/ makes. Buffers and pipelines live until their owner drops them,
/// which the decoder does only with no submission outstanding; writes and dispatches are recorded into the command buffer
/// the decoder begins and submits, and a write's host copy is kept until that submission completes.
class Htj2kDevice {
public:
    class Buffer {
    public:
        explicit Buffer (VideoExt::Buffer&& buffer) noexcept : _buffer(std::move(buffer)) {}
        std::uint32_t bytes () const noexcept { return static_cast<std::uint32_t>(_buffer.bytes()); }
        VkBuffer get () const noexcept { return _buffer.get(); }
    private:
        VideoExt::Buffer _buffer;
    };
    struct Pipeline {   // destroyed in reverse: the pipeline, then its layout, then its set's layout
        OwnedDescriptorSetLayout set_layout;
        OwnedPipelineLayout      layout;
        OwnedPipeline            pipeline;
        std::uint32_t            buffers = 0, push_constant_bytes = 0;
    };

    Htj2kDevice (const Device::Impl& vk, VkCommandBuffer command, VkDescriptorPool sets) noexcept : _vk(vk), _command(command), _sets(sets) {}

    Iris::Result create_pipeline (const Htj2k::PipelineDesc& desc, std::optional<Pipeline>& made) noexcept
    {
        if (desc.buffers > Htj2k::BUFFERS_MAX || desc.push_constant_bytes > Htj2k::PUSH_CONSTANT_BYTES_MAX ||
            desc.push_constant_bytes % Htj2k::WORD_BYTES != 0)
            return refusal("a pipeline of " + std::to_string(desc.buffers) + " buffers and " + std::to_string(desc.push_constant_bytes) +
                           " bytes of push constants, past " + std::to_string(Htj2k::BUFFERS_MAX) + " and " +
                           std::to_string(Htj2k::PUSH_CONSTANT_BYTES_MAX) + " whole words");
        try {
            made.emplace(make_pipeline(desc));
            return Iris::Result::success();
        } catch (const std::exception& error) {
            return device_failure(error);
        }
    }

    Iris::Result create_buffer (const Htj2k::BufferDesc& desc, std::optional<Buffer>& made) noexcept
    {
        if (desc.bytes == 0 || desc.bytes % Htj2k::WORD_BYTES != 0)
            return refusal("a buffer of " + std::to_string(desc.bytes) + " bytes, not a positive number of whole words");
        try {
            const Memory memory = desc.memory == Htj2k::Memory::DEVICE_LOCAL ? Memory::DEVICE_LOCAL : Memory::HOST_RANDOM;
            made.emplace(VideoExt::Buffer(_vk._allocator.get(), desc.bytes, STAGE_BUFFER_USAGE, memory));
            return Iris::Result::success();
        } catch (const std::exception& error) {
            return device_failure(error);
        }
    }

    /// @p bytes copied into a host buffer kept until the submission completes, and from it into @p buffer at @p offset by a
    /// copy recorded here, so a later stage reads them.
    Iris::Result write_buffer (const Buffer& buffer, std::size_t offset, std::span<const std::byte> bytes) noexcept
    {
        if (offset % Htj2k::WORD_BYTES != 0 || bytes.size() % Htj2k::WORD_BYTES != 0 || bytes.empty() || offset > buffer.bytes() ||
            buffer.bytes() - offset < bytes.size())
            return refusal(std::to_string(bytes.size()) + " bytes at " + std::to_string(offset) + " of a buffer of " +
                           std::to_string(buffer.bytes()) + ", not whole words within it");
        try {
            VideoExt::Buffer& staged = _staged.emplace_back(_vk._allocator.get(), bytes.size(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT, Memory::HOST_WRITTEN);
            std::memcpy(staged.mapped(), bytes.data(), bytes.size());
            staged.flush(0, bytes.size());
            const VkBufferCopy region {.srcOffset = 0, .dstOffset = offset, .size = bytes.size()};
            _vk._table.cmdCopyBuffer(_command, staged.get(), buffer.get(), 1, &region);
            barrier(_vk._table, _command, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, NEXT_STAGES, NEXT_ACCESS);
            return Iris::Result::success();
        } catch (const std::exception& error) {
            return device_failure(error);
        }
    }

    Iris::Result dispatch (const Htj2k::Dispatch<Htj2kDevice>& dispatch) noexcept
    {
        const Pipeline& pipeline = dispatch.pipeline;
        if (dispatch.buffers.size() != pipeline.buffers || dispatch.push_constants.size() != pipeline.push_constant_bytes)
            return refusal("a dispatch of " + std::to_string(dispatch.buffers.size()) + " buffers and " + std::to_string(dispatch.push_constants.size()) +
                           " bytes of push constants, where its pipeline binds " + std::to_string(pipeline.buffers) + " and takes " +
                           std::to_string(pipeline.push_constant_bytes));
        for (const std::uint32_t groups : dispatch.groups)
            if (groups == 0 || groups > Htj2k::WORKGROUPS_MAX)
                return refusal("a dispatch of " + std::to_string(groups) + " workgroups along an axis, outside 1 to " + std::to_string(Htj2k::WORKGROUPS_MAX));
        try {
            record(dispatch);
            return Iris::Result::success();
        } catch (const std::exception& error) {
            return device_failure(error);
        }
    }

    /// The writes' host copies let go, once the submission that read them has completed.
    void release_staged () noexcept { _staged.clear(); }

private:
    Pipeline make_pipeline (const Htj2k::PipelineDesc& desc) const
    {
        const vkb::DispatchTable& vk = _vk._table;
        std::vector<VkDescriptorSetLayoutBinding> bindings(desc.buffers);
        for (std::uint32_t at = 0; at < desc.buffers; ++at)
            bindings[at] = {.binding = Htj2k::FIRST_BUFFER_BINDING + at, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                            .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT};
        const VkDescriptorSetLayoutCreateInfo set {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = desc.buffers,
                                                   .pBindings = bindings.data()};
        VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
        check(vk.createDescriptorSetLayout(&set, nullptr, &set_layout), "vkCreateDescriptorSetLayout");
        Pipeline made {.set_layout = OwnedDescriptorSetLayout(vk, set_layout), .buffers = desc.buffers,
                       .push_constant_bytes = desc.push_constant_bytes};
        const VkPushConstantRange push {.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .offset = 0, .size = desc.push_constant_bytes};
        const VkPipelineLayoutCreateInfo layout {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                                 .pSetLayouts = &set_layout, .pushConstantRangeCount = desc.push_constant_bytes == 0 ? 0u : 1u,
                                                 .pPushConstantRanges = &push};
        VkPipelineLayout pipeline_layout = VK_NULL_HANDLE;
        check(vk.createPipelineLayout(&layout, nullptr, &pipeline_layout), "vkCreatePipelineLayout");
        made.layout = OwnedPipelineLayout(vk, pipeline_layout);
        const VkShaderModuleCreateInfo module {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = desc.spirv.size_bytes(),
                                               .pCode = desc.spirv.data()};
        VkShaderModule shader = VK_NULL_HANDLE;
        check(vk.createShaderModule(&module, nullptr, &shader), "vkCreateShaderModule");
        const OwnedShaderModule owned_shader(vk, shader);   // the pipeline keeps what it needs of it
        const std::string entry(desc.entry);
        VkComputePipelineCreateInfo pipeline {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        pipeline.stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                          .module = shader, .pName = entry.c_str()};
        pipeline.layout = pipeline_layout;
        VkPipeline compute = VK_NULL_HANDLE;
        check(vk.createComputePipelines(VK_NULL_HANDLE, 1, &pipeline, nullptr, &compute), "vkCreateComputePipelines");
        made.pipeline = OwnedPipeline(vk, compute);
        return made;
    }

    /// The dispatch, its buffers bound whole from FIRST_BUFFER_BINDING in a set of the decoder's pool, then a barrier, so
    /// whatever is recorded after it sees what it wrote.
    void record (const Htj2k::Dispatch<Htj2kDevice>& dispatch) const
    {
        const vkb::DispatchTable& vk = _vk._table;
        const Pipeline& pipeline = dispatch.pipeline;
        const VkDescriptorSetLayout set_layout = pipeline.set_layout.get();
        const VkDescriptorSetAllocateInfo allocate {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = _sets,
                                                    .descriptorSetCount = 1, .pSetLayouts = &set_layout};
        VkDescriptorSet set = VK_NULL_HANDLE;
        check(vk.allocateDescriptorSets(&allocate, &set), "vkAllocateDescriptorSets");
        std::vector<VkDescriptorBufferInfo> buffers(dispatch.buffers.size());
        std::vector<VkWriteDescriptorSet> writes(dispatch.buffers.size());
        for (std::size_t at = 0; at < buffers.size(); ++at) {
            buffers[at] = {.buffer = dispatch.buffers[at]->get(), .offset = 0, .range = VK_WHOLE_SIZE};
            writes[at] = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set,
                          .dstBinding = Htj2k::FIRST_BUFFER_BINDING + static_cast<std::uint32_t>(at), .descriptorCount = 1,
                          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &buffers[at]};
        }
        vk.updateDescriptorSets(static_cast<std::uint32_t>(writes.size()), writes.data(), 0, nullptr);
        vk.cmdBindPipeline(_command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline.pipeline.get());
        vk.cmdBindDescriptorSets(_command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline.layout.get(), 0, 1, &set, 0, nullptr);
        if (!dispatch.push_constants.empty())
            vk.cmdPushConstants(_command, pipeline.layout.get(), VK_SHADER_STAGE_COMPUTE_BIT, 0,
                                static_cast<std::uint32_t>(dispatch.push_constants.size()), dispatch.push_constants.data());
        vk.cmdDispatch(_command, dispatch.groups[0], dispatch.groups[1], dispatch.groups[2]);
        barrier(vk, _command, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, NEXT_STAGES, NEXT_ACCESS);
    }

    const Device::Impl&           _vk;
    VkCommandBuffer               _command;
    VkDescriptorPool              _sets;
    std::vector<VideoExt::Buffer> _staged;
};
static_assert(Htj2k::ComputeDevice<Htj2kDevice>, "the adapter offers every operation Iris-HTJ2K's batch functions call");
} // namespace

struct FrameList;
/// One batch laid out for the device: Iris-HTJ2K's layout, the codestreams joined as the layout places them, the GPU's
/// copies of each piece's rows into the arena, and the list's frame each taken frame is, in the order taken. The list it
/// belongs to is set when the list is queued.
struct PreparedBatch {
    Htj2k::FrameBatchLayout    layout;
    std::vector<std::byte>     codestreams;
    std::vector<VkBufferCopy>  pieces;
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
/// The batches in flight at once: one recorded and submitted while the other decodes, so the device's thread never waits
/// for a batch to finish before it can submit the next (to measure, OpenGpuSpeed_48.7).
constexpr std::size_t BATCHES_IN_FLIGHT = 2;

/// @p piece's rows as the GPU's copies, from its frame's RGB8 at @p frame_offset (@p columns wide) into the arena.
void append_rows (std::vector<VkBufferCopy>& rows, const ArenaPiece& piece, std::size_t frame_offset, std::uint32_t columns)
{
    for (std::uint32_t y = 0; y < piece.height; ++y)
        rows.push_back({.srcOffset = frame_offset + (std::size_t {piece.frame_y + y} * columns + piece.frame_x) * RGB_BYTES,
                        .dstOffset = piece.arena_offset + y * piece.arena_pitch, .size = piece.width * RGB_BYTES});
}

/// The CPU's writes to each piece's rows made visible to the GPU, and the GPU's to the CPU.
void flush_pieces (const Buffer& arena, std::span<const VkBufferCopy> pieces)
{
    for (const VkBufferCopy& row : pieces) arena.flush(row.dstOffset, row.size);
}
void invalidate_pieces (const Buffer& arena, std::span<const VkBufferCopy> pieces)
{
    for (const VkBufferCopy& row : pieces) arena.invalidate(row.dstOffset, row.size);
}

/// A list's batch delivered: its frames' outcomes, or its error, and the list's completion called with all of them once its
/// last batch is in.
void deliver (FrameList& list, std::span<const std::size_t> frames, const std::vector<bool>& decoded, const std::string& error) noexcept
{
    for (std::size_t k = 0; k < frames.size() && k < decoded.size(); ++k) list.decoded[frames[k]] = decoded[k];
    if (!error.empty() && list.error.empty()) list.error = error;
    if (--list.batches_left != 0) return;
    if (list.error.empty()) list.done(std::move(list.decoded), {});
    else list.done({}, list.error);
}
} // namespace

struct FrameDecoder::Impl {
    /// One batch in flight: its command buffer, descriptor sets and fence, the adapter recording into them, the device's
    /// buffers it decodes in, and the host memory its code blocks' statuses come back to.
    struct Slot {
        OwnedCommandPool                pool;
        VkCommandBuffer                 command = VK_NULL_HANDLE;
        OwnedFence                      done;
        OwnedDescriptorPool             sets;
        std::unique_ptr<Htj2kDevice>    device;
        Htj2k::FrameRun<Htj2kDevice>    run;
        VideoExt::Buffer                statuses;
        std::shared_ptr<PreparedBatch>  batch;   // in flight while set
        std::chrono::steady_clock::time_point submitted;
        // A batch that hung or lost the device: the GPU may still read the slot's buffers, so the slot is never used again.
        bool                            is_lost = false;
    };

    Device::Impl&                              _vk;
    std::array<Slot, BATCHES_IN_FLIGHT>        _slots;
    Htj2k::FrameStages<Htj2kDevice>            _stages;   // made through the first slot's adapter, used by every slot's
    std::deque<std::shared_ptr<PreparedBatch>> _queued;

    explicit Impl (Device::Impl& vk) : _vk(vk)
    {
        for (Slot& slot : _slots) make_slot(slot);
        Slot& first = _slots.front();
        begin(first);
        must(Htj2k::make_frame_stages(*first.device, _stages), "Iris-HTJ2K's stages");
        submit(first);
        const VkFence fence = first.done.get();
        check(_vk._table.waitForFences(1, &fence, VK_TRUE, FENCE_TIMEOUT_NS), "vkWaitForFences (Iris-HTJ2K's tables)");
        settle(first);
    }

    void make_slot (Slot& slot) const
    {
        const vkb::DispatchTable& vk = _vk._table;
        const VkCommandPoolCreateInfo pool {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                            .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = _vk._compute.family};
        VkCommandPool command_pool = VK_NULL_HANDLE;
        check(vk.createCommandPool(&pool, nullptr, &command_pool), "vkCreateCommandPool");
        slot.pool = OwnedCommandPool(vk, command_pool);
        const VkCommandBufferAllocateInfo command {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = command_pool,
                                                   .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
        check(vk.allocateCommandBuffers(&command, &slot.command), "vkAllocateCommandBuffers");
        const VkFenceCreateInfo fence {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        VkFence done = VK_NULL_HANDLE;
        check(vk.createFence(&fence, nullptr, &done), "vkCreateFence");
        slot.done = OwnedFence(vk, done);
        const VkDescriptorPoolSize size {.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = DISPATCHES_MAX * Htj2k::BUFFERS_MAX};
        const VkDescriptorPoolCreateInfo sets {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = DISPATCHES_MAX,
                                               .poolSizeCount = 1, .pPoolSizes = &size};
        VkDescriptorPool descriptor_pool = VK_NULL_HANDLE;
        check(vk.createDescriptorPool(&sets, nullptr, &descriptor_pool), "vkCreateDescriptorPool");
        slot.sets = OwnedDescriptorPool(vk, descriptor_pool);
        slot.device = std::make_unique<Htj2kDevice>(_vk, slot.command, descriptor_pool);
    }

    void begin (Slot& slot) const
    {
        const VkCommandBufferBeginInfo info {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        check(_vk._table.resetCommandBuffer(slot.command, 0), "vkResetCommandBuffer");
        check(_vk._table.beginCommandBuffer(slot.command, &info), "vkBeginCommandBuffer");
    }
    void submit (Slot& slot)
    {
        const vkb::DispatchTable& vk = _vk._table;
        check(vk.endCommandBuffer(slot.command), "vkEndCommandBuffer");
        const VkCommandBufferSubmitInfo command {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = slot.command};
        const VkSubmitInfo2 info {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .commandBufferInfoCount = 1, .pCommandBufferInfos = &command};
        check(vk.queueSubmit2(_vk._compute.queue, 1, &info, slot.done.get()), "vkQueueSubmit2 (the frames' decode)");
        slot.submitted = std::chrono::steady_clock::now();
    }
    /// After the slot's submission completed, or was never made: its fence, descriptor sets and host copies freed for the
    /// next batch.
    void settle (Slot& slot) const
    {
        const VkFence fence = slot.done.get();
        check(_vk._table.resetFences(1, &fence), "vkResetFences");
        check(_vk._table.resetDescriptorPool(slot.sets.get(), 0), "vkResetDescriptorPool");
        slot.device->release_staged();
    }

    /// @p batch recorded into the free @p slot and submitted: its codestreams and code blocks uploaded, its three stages,
    /// the statuses copied back and its pieces copied into @p arena, whose bytes the CPU wrote before (the tiles whitened)
    /// are flushed first.
    void start (Slot& slot, std::shared_ptr<PreparedBatch> batch, const Buffer& arena)
    {
        must(Htj2k::grow_frame_run(*slot.device, slot.run, batch->layout), "the batch's buffers");
        Htj2k::FrameBufferSizes sizes;
        must(Htj2k::frame_buffer_sizes(batch->layout, sizes), "the batch's sizes");
        if (slot.statuses.bytes() < sizes.status)
            slot.statuses = VideoExt::Buffer(_vk._allocator.get(), sizes.status, VK_BUFFER_USAGE_TRANSFER_DST_BIT, Memory::HOST_RANDOM);
        begin(slot);
        Htj2kDevice& device = *slot.device;
        must(device.write_buffer(*slot.run.codestream, 0, batch->codestreams), "the codestreams' upload");
        must(device.write_buffer(*slot.run.blocks, 0, std::as_bytes(std::span(batch->layout.blocks))), "the code blocks' upload");
        must(Htj2k::record_frames(device, _stages, slot.run, batch->layout), "the frames' stages");
        const vkb::DispatchTable& vk = _vk._table;
        const VkBufferCopy statuses {.srcOffset = 0, .dstOffset = 0, .size = sizes.status};
        vk.cmdCopyBuffer(slot.command, slot.run.status->get(), slot.statuses.get(), 1, &statuses);
        flush_pieces(arena, batch->pieces);
        if (!batch->pieces.empty())
            vk.cmdCopyBuffer(slot.command, slot.run.rgb->get(), arena.get(), static_cast<std::uint32_t>(batch->pieces.size()), batch->pieces.data());
        barrier(vk, slot.command, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
        submit(slot);
        slot.batch = std::move(batch);
    }

    /// The slot's completed batch delivered to its list: each taken frame decoded where its every code block was.
    void retire (Slot& slot, const Buffer& arena) noexcept
    {
        std::shared_ptr<PreparedBatch> batch = std::move(slot.batch);
        std::vector<bool> decoded(batch->frames.size(), false);
        std::string error;
        try {
            settle(slot);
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
        try {
            slot.batch.reset();
            check(_vk._table.resetCommandBuffer(slot.command, 0), "vkResetCommandBuffer");
            check(_vk._table.resetDescriptorPool(slot.sets.get(), 0), "vkResetDescriptorPool");
            slot.device->release_staged();
        } catch (const std::exception&) {   // the batch's error below is the one its list reports
        }
        deliver(*batch->list, {}, {}, std::string("Vulkan: ") + failure.what());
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

    void pump (const Buffer& arena) noexcept
    {
        for (Slot& slot : _slots) {
            if (!slot.batch) continue;
            const VkResult status = _vk._table.getFenceStatus(slot.done.get());
            if (status == VK_NOT_READY) continue;
            if (status == VK_SUCCESS) retire(slot, arena);
            else lose(slot, "vkGetFenceStatus: VkResult " + std::to_string(int(status)));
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
                start(slot, batch, arena);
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
    // Batch after batch, each of the frames still offered that take_frames lays out within PLANE_BYTES_MAX, until a batch
    // takes none: what is left (a frame the stages do not decode, or of another shape) stays the CPU's.
    PreparedFrames prepared {.frames = frames.size()};
    std::vector<std::size_t> offered(frames.size());
    for (std::size_t at = 0; at < offered.size(); ++at) offered[at] = at;
    const std::size_t frame_bytes = std::size_t {columns} * rows * RGB_BYTES;
    while (!offered.empty()) {
        std::vector<std::span<const std::uint8_t>> codestreams;
        for (const std::size_t at : offered) codestreams.push_back(frames[at].codestream);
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
            for (const ArenaPiece& piece : frames[frame].pieces) append_rows(batch->pieces, piece, k * frame_bytes, columns);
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
        done(std::vector<bool>(frames.frames, false), {});
        return;
    }
    auto list = std::make_shared<FrameList>(FrameList {.decoded = std::vector<bool>(frames.frames, false),
                                                       .batches_left = frames.batches.size(), .done = std::move(done)});
    for (std::shared_ptr<PreparedBatch>& batch : frames.batches) {
        batch->list = list;
        _impl->_queued.push_back(std::move(batch));
    }
}

void FrameDecoder::pump (const Buffer& arena) noexcept
{
    _impl->pump(arena);
}

bool FrameDecoder::is_busy () const noexcept
{
    if (!_impl->_queued.empty()) return true;
    return std::ranges::any_of(_impl->_slots, [](const Impl::Slot& slot) { return slot.batch != nullptr; });
}

void FrameDecoder::wait (const Buffer& arena, std::uint64_t nanoseconds) noexcept
{
    Impl::Slot* oldest = nullptr;
    for (Impl::Slot& slot : _impl->_slots)
        if (slot.batch && (!oldest || slot.submitted < oldest->submitted)) oldest = &slot;
    if (oldest) {
        const VkFence fence = oldest->done.get();
        const VkResult waited = _impl->_vk._table.waitForFences(1, &fence, VK_TRUE, nanoseconds);
        const auto in_flight = std::chrono::steady_clock::now() - oldest->submitted;
        if (waited == VK_TIMEOUT && in_flight > std::chrono::nanoseconds(FENCE_TIMEOUT_NS))
            _impl->lose(*oldest, "a batch of frames not decoded in a minute: the device is hung");
    }
    _impl->pump(arena);
}
} // namespace IrisSlide::VideoExt
