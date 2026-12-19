// Copyright (c) 2026 Aptix Bio
//
//  IrisSlideVideoHtj2k.hpp
//  RTM Decode_16, Decode_17
//
//  Iris-HTJ2K's ComputeDevice concept met on the device src/video-ext/ makes (ARCHITECTURE D49; Iris-HTJ2K brings its
//  GPU stages, Iris-Slide brings the device): its buffers are VMA's, its pipelines bind their buffers from Iris-HTJ2K's
//  FIRST_BUFFER_BINDING, and each write and dispatch is recorded into its Submission, a memory barrier after each, so a
//  stage sees what the one before it wrote. The frames' decode (IrisSlideVideoFrames.cpp) records a batch's stages on one
//  each, and the tests hold each stage on it to its CPU kernel (tests/video_htj2k_test.cpp), so the stages run on one
//  device in the library and its tests (ByovTestDevice_48.16).
//
#ifndef IrisSlideVideoHtj2k_hpp
#define IrisSlideVideoHtj2k_hpp
#include "video-ext/IrisSlideVideoDevicePriv.hpp"
#include <IrisHtj2kDevice.hpp>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace IrisSlide::VideoExt {
/// Iris-HTJ2K's ComputeDevice on one Submission. Buffers and pipelines live until their owner drops them, which the owner
/// does only with no submission outstanding that reads them.
class Htj2kDevice : public Submission {
public:
    /// The dispatches one batch of frames records, each taking one descriptor set: the HT cleanup, two lifting passes a
    /// wavelet level, and the inverse color transform.
    static constexpr std::uint32_t DISPATCHES_MAX =
        1 + Iris::Htj2k::LIFTING_PASSES * Iris::SIMD::WAVELET_LEVELS_MAX + 1;

    /// A buffer of the device, its size as Iris-HTJ2K counts it; mapped for its life where its memory is the host's.
    class Buffer : public VideoExt::Buffer {
    public:
        explicit Buffer (VideoExt::Buffer&& buffer) noexcept : VideoExt::Buffer(std::move(buffer)) {}
        std::uint32_t bytes () const noexcept { return static_cast<std::uint32_t>(VideoExt::Buffer::bytes()); }
    };
    struct Pipeline : ComputePipeline {
        std::uint32_t buffers = 0, push_constant_bytes = 0;
    };

    /// On @p device, with descriptor sets for @p dispatches dispatches a submission. Throws naming the call that failed.
    Htj2kDevice (const Device::Impl& device, std::uint32_t dispatches) : Submission(device, dispatches, Iris::Htj2k::BUFFERS_MAX) {}

    Iris::Result create_pipeline (const Iris::Htj2k::PipelineDesc& desc, std::optional<Pipeline>& made) noexcept
    {
        namespace Htj2k = Iris::Htj2k;
        if (desc.buffers > Htj2k::BUFFERS_MAX || desc.push_constant_bytes > Htj2k::PUSH_CONSTANT_BYTES_MAX ||
            desc.push_constant_bytes % Htj2k::WORD_BYTES != 0)
            return refusal("a pipeline of " + std::to_string(desc.buffers) + " buffers and " + std::to_string(desc.push_constant_bytes) +
                           " bytes of push constants, past " + std::to_string(Htj2k::BUFFERS_MAX) + " and " +
                           std::to_string(Htj2k::PUSH_CONSTANT_BYTES_MAX) + " whole words");
        try {
            const std::string entry(desc.entry);
            made.emplace(Pipeline {make_compute_pipeline(_vk._table, desc.spirv, entry.c_str(), Htj2k::FIRST_BUFFER_BINDING, desc.buffers,
                                                         desc.push_constant_bytes),
                                   desc.buffers, desc.push_constant_bytes});
            return Iris::Result::success();
        } catch (const std::exception& error) {
            return device_failure(error);
        }
    }

    Iris::Result create_buffer (const Iris::Htj2k::BufferDesc& desc, std::optional<Buffer>& made) noexcept
    {
        if (desc.bytes == 0 || desc.bytes % Iris::Htj2k::WORD_BYTES != 0)
            return refusal("a buffer of " + std::to_string(desc.bytes) + " bytes, where a positive number of whole words is required");
        try {
            const Memory memory = desc.memory == Iris::Htj2k::Memory::DEVICE_LOCAL ? Memory::DEVICE_LOCAL : Memory::HOST_RANDOM;
            made.emplace(VideoExt::Buffer(_vk._allocator.get(), desc.bytes, STAGE_BUFFER_USAGE, memory));
            return Iris::Result::success();
        } catch (const std::exception& error) {
            return device_failure(error);
        }
    }

    /// @p bytes staged in host memory kept until the submission completes, and copied from there into @p buffer at
    /// @p offset by a copy recorded here, so a later stage reads them.
    Iris::Result write_buffer (const Buffer& buffer, std::size_t offset, std::span<const std::byte> bytes) noexcept
    {
        if (offset % Iris::Htj2k::WORD_BYTES != 0 || bytes.size() % Iris::Htj2k::WORD_BYTES != 0 || bytes.empty() ||
            offset > buffer.bytes() || buffer.bytes() - offset < bytes.size())
            return refusal(std::to_string(bytes.size()) + " bytes at " + std::to_string(offset) + " of a buffer of " +
                           std::to_string(buffer.bytes()) + ", where whole words within it are required");
        try {
            const VkBufferCopy region {.srcOffset = 0, .dstOffset = offset, .size = bytes.size()};
            _vk._table.cmdCopyBuffer(command(), staged(bytes).get(), buffer.get(), 1, &region);
            barrier(_vk._table, command(), VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, NEXT_STAGES, NEXT_ACCESS);
            return Iris::Result::success();
        } catch (const std::exception& error) {
            return device_failure(error);
        }
    }

    Iris::Result dispatch (const Iris::Htj2k::Dispatch<Htj2kDevice>& dispatch) noexcept
    {
        const Pipeline& pipeline = dispatch.pipeline;
        if (dispatch.buffers.size() != pipeline.buffers || dispatch.push_constants.size() != pipeline.push_constant_bytes)
            return refusal("a dispatch of " + std::to_string(dispatch.buffers.size()) + " buffers and " + std::to_string(dispatch.push_constants.size()) +
                           " bytes of push constants, where its pipeline binds " + std::to_string(pipeline.buffers) + " and takes " +
                           std::to_string(pipeline.push_constant_bytes));
        for (const std::uint32_t groups : dispatch.groups)
            if (groups == 0 || groups > Iris::Htj2k::WORKGROUPS_MAX)
                return refusal("a dispatch of " + std::to_string(groups) + " workgroups along an axis, outside 1 to " +
                               std::to_string(Iris::Htj2k::WORKGROUPS_MAX));
        try {
            record(dispatch);
            return Iris::Result::success();
        } catch (const std::exception& error) {
            return device_failure(error);
        }
    }

private:
    static constexpr VkBufferUsageFlags STAGE_BUFFER_USAGE =
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    // What a stage's next command reads: the next stage's buffers, or the copies out of them.
    static constexpr VkPipelineStageFlags2 NEXT_STAGES = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_COPY_BIT;
    static constexpr VkAccessFlags2 NEXT_ACCESS = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT |
                                                  VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT;

    /// A request no stage may make: refused before anything is recorded.
    static Iris::Result refusal (const std::string& why)
    {
        return Iris::Result::failure(Iris::Domain::IRIS_HEADERS, Iris::HeadersError::SIMD_INVALID_ARGUMENT, "Vulkan: " + why);
    }
    /// A device call that failed: the stage's buffers or pipelines could not be made or recorded.
    static Iris::Result device_failure (const std::exception& error)
    {
        return Iris::Result::failure(Iris::Domain::IRIS_HEADERS, Iris::HeadersError::SIMD_ALLOCATION_FAILED, std::string("Vulkan: ") + error.what());
    }

    /// The dispatch, its buffers bound whole from FIRST_BUFFER_BINDING in a set of the submission's pool, then a barrier,
    /// so whatever is recorded after it sees what it wrote.
    void record (const Iris::Htj2k::Dispatch<Htj2kDevice>& dispatch) const
    {
        const vkb::DispatchTable& vk = _vk._table;
        const Pipeline& pipeline = dispatch.pipeline;
        const VkDescriptorSet bound = set(pipeline.set_layout.get());
        std::vector<VkDescriptorBufferInfo> buffers(dispatch.buffers.size());
        std::vector<VkWriteDescriptorSet> writes(dispatch.buffers.size());
        for (std::size_t at = 0; at < buffers.size(); ++at) {
            buffers[at] = {.buffer = dispatch.buffers[at]->get(), .offset = 0, .range = VK_WHOLE_SIZE};
            writes[at] = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = bound,
                          .dstBinding = Iris::Htj2k::FIRST_BUFFER_BINDING + static_cast<std::uint32_t>(at), .descriptorCount = 1,
                          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &buffers[at]};
        }
        vk.updateDescriptorSets(static_cast<std::uint32_t>(writes.size()), writes.data(), 0, nullptr);
        vk.cmdBindPipeline(command(), VK_PIPELINE_BIND_POINT_COMPUTE, pipeline.pipeline.get());
        vk.cmdBindDescriptorSets(command(), VK_PIPELINE_BIND_POINT_COMPUTE, pipeline.layout.get(), 0, 1, &bound, 0, nullptr);
        if (!dispatch.push_constants.empty())
            vk.cmdPushConstants(command(), pipeline.layout.get(), VK_SHADER_STAGE_COMPUTE_BIT, 0,
                                static_cast<std::uint32_t>(dispatch.push_constants.size()), dispatch.push_constants.data());
        vk.cmdDispatch(command(), dispatch.groups[0], dispatch.groups[1], dispatch.groups[2]);
        barrier(vk, command(), VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, NEXT_STAGES, NEXT_ACCESS);
    }
};
static_assert(Iris::Htj2k::ComputeDevice<Htj2kDevice>, "the adapter offers every operation Iris-HTJ2K's batch functions call");
} // namespace IrisSlide::VideoExt
#endif /* IrisSlideVideoHtj2k_hpp */
