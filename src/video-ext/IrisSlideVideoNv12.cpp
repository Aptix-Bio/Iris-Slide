// Copyright (c) 2026 Aptix Bio
//
//  IrisSlideVideoNv12.cpp
//  RTM Encode_42
//
//  The tile's RGB to NV12 conversion on the GPU (IrisSlideVideoNv12.hpp).
//
#include "video-ext/IrisSlideVideoNv12.hpp"
#include "video-ext/IrisSlideShaderRgbToNv12.hpp"
#include <array>

namespace IrisSlide::VideoExt {
namespace {
/// The shader's push constants (rgb_to_nv12.comp's Tile).
struct ShaderTile {
    std::uint32_t source_word;
    std::uint32_t bytes_per_pixel;
    std::uint32_t side;
};
constexpr std::uint32_t SOURCE_BINDING = 0, NV12_BINDING = 1;
} // namespace

Nv12Pass::Nv12Pass (const Device::Impl& device) : _table(device._table)
{
    const VkShaderModuleCreateInfo module {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                           .codeSize = Shaders::RGB_TO_NV12.size() * sizeof(std::uint32_t),
                                           .pCode = Shaders::RGB_TO_NV12.data()};
    VkShaderModule shader = VK_NULL_HANDLE;
    check(_table.createShaderModule(&module, nullptr, &shader), "vkCreateShaderModule");
    _shader = OwnedShaderModule(_table, shader);
    std::array<VkDescriptorSetLayoutBinding, BUFFERS> bindings {};
    for (std::uint32_t binding = 0; binding < BUFFERS; ++binding)
        bindings[binding] = {.binding = binding, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1,
                             .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT};
    const VkDescriptorSetLayoutCreateInfo set {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = BUFFERS,
                                               .pBindings = bindings.data()};
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    check(_table.createDescriptorSetLayout(&set, nullptr, &set_layout), "vkCreateDescriptorSetLayout");
    _set_layout = OwnedDescriptorSetLayout(_table, set_layout);
    const VkPushConstantRange push {.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .offset = 0, .size = sizeof(ShaderTile)};
    const VkPipelineLayoutCreateInfo layout {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                             .pSetLayouts = &set_layout, .pushConstantRangeCount = 1, .pPushConstantRanges = &push};
    VkPipelineLayout pipeline_layout = VK_NULL_HANDLE;
    check(_table.createPipelineLayout(&layout, nullptr, &pipeline_layout), "vkCreatePipelineLayout");
    _pipeline_layout = OwnedPipelineLayout(_table, pipeline_layout);
    VkComputePipelineCreateInfo pipeline {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    pipeline.stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                      .module = shader, .pName = "main"};
    pipeline.layout = pipeline_layout;
    VkPipeline made = VK_NULL_HANDLE;
    check(_table.createComputePipelines(VK_NULL_HANDLE, 1, &pipeline, nullptr, &made), "vkCreateComputePipelines");
    _pipeline = OwnedPipeline(_table, made);
}

void Nv12Pass::record (VkCommandBuffer command, VkDescriptorSet set, VkBuffer source, std::uint32_t source_word, PixelLayout layout,
                       VkBuffer nv12, std::uint32_t length) const
{
    const std::array<VkDescriptorBufferInfo, BUFFERS> buffers {VkDescriptorBufferInfo {.buffer = source, .offset = 0, .range = VK_WHOLE_SIZE},
                                                               VkDescriptorBufferInfo {.buffer = nv12, .offset = 0, .range = VK_WHOLE_SIZE}};
    std::array<VkWriteDescriptorSet, BUFFERS> writes {};
    for (const std::uint32_t binding : {SOURCE_BINDING, NV12_BINDING})
        writes[binding] = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = binding, .descriptorCount = 1,
                           .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &buffers[binding]};
    _table.updateDescriptorSets(BUFFERS, writes.data(), 0, nullptr);
    _table.cmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, _pipeline.get());
    _table.cmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, _pipeline_layout.get(), 0, 1, &set, 0, nullptr);
    const ShaderTile push {.source_word = source_word, .bytes_per_pixel = std::uint8_t(layout), .side = length};
    _table.cmdPushConstants(command, _pipeline_layout.get(), VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
    _table.cmdDispatch(command, length / NV12_WORKGROUP_PIXELS_ACROSS, length / NV12_WORKGROUP_PIXELS_DOWN, 1);
}
} // namespace IrisSlide::VideoExt
