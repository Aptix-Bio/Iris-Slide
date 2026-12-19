// Copyright (c) 2026 Aptix Bio
//
// The cipher encoder's test fixture, shared by IrisSlideTests and IrisSlideDeviceHookTests: a source of tissue and glass.
#ifndef IrisSlideTestTissueSource_hpp
#define IrisSlideTestTissueSource_hpp
#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "IrisSlideEncoder.hpp"
#include "IrisSlideSource.hpp"

namespace encoder_test {
/// A slide of tissue-like texture on its left half and white glass on its right.
class TissueSource final : public IrisSlide::Source {
public:
    explicit TissueSource(IrisSlide::LayerSize size, bool glass_only = false) : _size(size), _glass_only(glass_only) {}
    /// Stored as frames of `frame_side` pixels (RTM Encode_35: a device's tier takes a source stored as frames), or with
    /// `planes` focal planes, each the same picture.
    struct Stored {
        std::uint32_t frame_side = 0;   ///< 0: not stored as frames
        std::uint32_t planes = 1;
    };
    TissueSource(IrisSlide::LayerSize size, Stored stored) : _size(size), _glass_only(false), _stored(stored) {}
    IrisSlide::LayerSize size() const noexcept override { return _size; }
    const IrisSlide::SourceMeasurements& measurements() const noexcept override { return _measurements; }
    std::uint32_t planes() const noexcept override { return _stored.planes; }
    std::optional<FrameGrid> frame_grid() const noexcept override
    {
        if (_stored.frame_side == 0) return std::nullopt;
        const std::uint32_t side = _stored.frame_side;
        return FrameGrid {.frame_columns = side, .frame_rows = side, .frames_across = static_cast<std::uint32_t>((_size.width + side - 1) / side),
                          .frames_down = static_cast<std::uint32_t>((_size.height + side - 1) / side)};
    }
    void decode_frame_rgb(std::uint32_t column, std::uint32_t row, std::uint32_t /*plane*/, std::span<std::uint8_t> rgb) override
    {
        const std::uint32_t side = _stored.frame_side;
        for (std::uint32_t y = 0; y < side; ++y)
            for (std::uint32_t x = 0; x < side; ++x) {
                const std::array<std::uint8_t, 4> px = pixel(std::uint64_t{column} * side + x, std::uint64_t{row} * side + y);
                std::copy_n(px.begin(), 3, &rgb[(std::size_t{y} * side + x) * 3]);
            }
    }
    std::uint64_t read_scratch_bytes() const noexcept override { return 0; }
    void read_tile(std::uint32_t x, std::uint32_t y, std::span<std::uint8_t> rgba) override
    {
        for (std::uint32_t plane = 0; plane < _stored.planes; ++plane)
            for (std::uint32_t row = 0; row < IrisSlide::RECUT_TILE; ++row)
                for (std::uint32_t column = 0; column < IrisSlide::RECUT_TILE; ++column) {
                    const std::array<std::uint8_t, 4> px = pixel(std::uint64_t{x} * IrisSlide::RECUT_TILE + column, std::uint64_t{y} * IrisSlide::RECUT_TILE + row);
                    std::copy_n(px.begin(), 4, &rgba[std::size_t{plane} * IrisSlide::TILE_BYTES + (std::size_t{row} * IrisSlide::RECUT_TILE + column) * 4]);
                }
    }
private:
    /// Pixel (gx, gy) of the picture: stained tissue over the left half, glass elsewhere.
    std::array<std::uint8_t, 4> pixel(std::uint64_t gx, std::uint64_t gy) const noexcept
    {
        const bool tissue = !_glass_only && gx < _size.width / 2 && gy < _size.height;
        const auto stain = [gx, gy](std::uint64_t a, std::uint64_t b, std::uint64_t base) {
            return static_cast<std::uint8_t>(base + ((gx * a + gy * b) % 37) + ((gx / 7 + gy / 5) % 23) * 2);
        };
        return {tissue ? stain(3, 5, 120) : std::uint8_t {0xF4}, tissue ? stain(7, 2, 60) : std::uint8_t {0xF4},
                tissue ? stain(4, 9, 130) : std::uint8_t {0xF6}, 0xFF};
    }
    IrisSlide::LayerSize _size;
    bool _glass_only;
    Stored _stored;
    IrisSlide::SourceMeasurements _measurements {.microns_per_pixel = 0.25, .magnification = 40.0};
};
} // namespace encoder_test
#endif /* IrisSlideTestTissueSource_hpp */
