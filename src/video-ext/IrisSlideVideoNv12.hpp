// Copyright (c) 2026 Aptix Bio
//
//  IrisSlideVideoNv12.hpp
//  RTM Encode_42
//
//  The tile's RGB to NV12 conversion on the GPU (ZeroCopyTiles_48.13, ARCHITECTURE D49): rgb_to_nv12.comp, embedded as
//  SPIR-V at build time, its pipeline and its recording. The AV1 tile encoder records it ahead of each encode; a device
//  made for compute alone runs it too, so it is checked where no video encoder is (HeadlessValidation_48.15).
//
#ifndef IrisSlideVideoNv12_hpp
#define IrisSlideVideoNv12_hpp
#include "video-ext/IrisSlideVideoAv1Tiles.hpp"
#include "video-ext/IrisSlideVideoDevicePriv.hpp"
#include <cstddef>
#include <cstdint>

namespace IrisSlide::VideoExt {
/// The pixels a workgroup of the shader converts: 8 x 8 invocations, each a 4 x 2 block.
constexpr std::uint32_t NV12_WORKGROUP_PIXELS_ACROSS = 32, NV12_WORKGROUP_PIXELS_DOWN = 16;
/// A tile's NV12 bytes, @p length pixels a side: its Y plane at a byte a pixel, then U and V interleaved at a quarter
/// of the pixels each.
constexpr std::size_t nv12_bytes (std::uint32_t length) noexcept
{
    return std::size_t {length} * length * 3 / 2;
}
/// Whether the shader takes a tile @p length pixels a side: a positive multiple of its workgroup's width.
constexpr bool is_nv12_tile_length (std::uint32_t length) noexcept
{
    return length > 0 && length % NV12_WORKGROUP_PIXELS_ACROSS == 0;
}

class Nv12Pass {
public:
    /// The buffers a conversion binds, in order: the tile's pixels and its NV12.
    static constexpr std::uint32_t BUFFERS = 2;
    /// The conversion's pipeline on @p device, which outlives it. Throws naming the failure.
    explicit Nv12Pass (const Device::Impl& device);
    /// The layout of the descriptor set each conversion in flight binds.
    VkDescriptorSetLayout set_layout () const noexcept { return _set_layout.get(); }
    /// Records into @p command the conversion of the tile @p length pixels a side (is_nv12_tile_length), in @p layout,
    /// at byte @p source_offset of @p source (a multiple of 4), into @p nv12 (nv12_bytes(length)); @p set, which no
    /// submission in flight binds, is written here. Only the tile's bytes are bound, from the device's storage-buffer
    /// alignment below them, so a tile arena of any size binds a range the device's limits take. Throws naming an offset
    /// that is not a whole word.
    void record (VkCommandBuffer command, VkDescriptorSet set, VkBuffer source, VkDeviceSize source_offset, PixelLayout layout,
                 VkBuffer nv12, std::uint32_t length) const;
private:
    const vkb::DispatchTable& _table;
    VkDeviceSize              _offset_alignment;   // the device's minStorageBufferOffsetAlignment
    OwnedShaderModule         _shader;
    OwnedDescriptorSetLayout  _set_layout;
    OwnedPipelineLayout       _pipeline_layout;
    OwnedPipeline             _pipeline;
};
} // namespace IrisSlide::VideoExt
#endif /* IrisSlideVideoNv12_hpp */
