// Test helpers shared by the tile encoders' tests (Av1TileEncode_27, BlockTileEncode_28): a
// synthetic textured tile and a source of any number of focal planes built from it, so an encode
// runs end to end with no slide file.
#pragma once
#include <cstdint>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "IrisSlideEncoder.hpp"
#include "IrisSlideEncoderOptions.hpp"
#include "IrisSlideMemoryPressure.hpp"
#include "encoder_test_support.hpp"

namespace stack_test {
using encoder_test::ScratchFolder;
using encoder_test::wait_for;
constexpr std::size_t SIDE = IrisSlide::RECUT_TILE;
constexpr std::size_t RGBA = IrisSlide::RGBA_BYTES;

/// A smooth tile with fine texture, as a stained slide's in-focus plane might look.
inline std::vector<std::uint8_t> in_focus_tile()
{
    std::vector<std::uint8_t> rgba(SIDE * SIDE * RGBA);
    for (std::size_t y = 0; y < SIDE; ++y)
        for (std::size_t x = 0; x < SIDE; ++x) {
            auto* px = &rgba[(y * SIDE + x) * RGBA];
            px[0] = static_cast<std::uint8_t>(64 + (x / 16 + y / 32) % 128 + ((x ^ y) & 7));
            px[1] = static_cast<std::uint8_t>(32 + (y * 3 / 64) % 160);
            px[2] = static_cast<std::uint8_t>(96 + (x * 5 / 128) % 96);
            px[3] = 0xFF;
        }
    return rgba;
}

/// A slide whose every tile is the in-focus pattern shifted by its position, white past its
/// extent; with several planes, plane p is that tile raised by p · PLANE_LIFT, so each plane is
/// told apart.
constexpr std::uint8_t PLANE_LIFT = 12;
class StackSource final : public IrisSlide::Source {
public:
    StackSource(IrisSlide::LayerSize size, std::uint32_t planes) : _size(size), _planes(planes) {}
    IrisSlide::LayerSize size() const noexcept override { return _size; }
    const IrisSlide::SourceMeasurements& measurements() const noexcept override { return _measurements; }
    std::uint32_t planes() const noexcept override { return _planes; }
    std::uint64_t read_scratch_bytes() const noexcept override { return 0; }
    void read_tile(std::uint32_t x, std::uint32_t y, std::span<std::uint8_t> rgba) override
    {
        const auto pattern = in_focus_tile();
        if (rgba.size() != _planes * pattern.size())
            throw std::invalid_argument("a tile of " + std::to_string(_planes) + " planes takes " +
                                        std::to_string(_planes * pattern.size()) + " bytes; " + std::to_string(rgba.size()) + " were given");
        for (std::uint32_t plane = 0; plane < _planes; ++plane)
            for (std::size_t i = 0; i < pattern.size(); ++i) {
                const std::size_t pixel = i / RGBA, gx = std::size_t{x} * SIDE + pixel % SIDE, gy = std::size_t{y} * SIDE + pixel / SIDE;
                const bool inside = gx < _size.width && gy < _size.height;
                rgba[plane * pattern.size() + i] = inside ? static_cast<std::uint8_t>(pattern[i] + x + y + plane * PLANE_LIFT) : 0xFF;
            }
    }
private:
    IrisSlide::LayerSize _size;
    std::uint32_t _planes;
    IrisSlide::SourceMeasurements _measurements {.microns_per_pixel = 0.25, .magnification = 40.0, .microns_between_planes = 1.0};
};

constexpr IrisSlide::LayerSize SLIDE {.width = 600, .height = 520};   // 3 x 3 tiles, then 2 x 2, then 1

/// Encodes a StackSource of @p planes into @p folder in @p encoding at @p effort, its subsampling
/// the encoding's default; the created encoder's Result, and its last progress when created.
inline Iris::Result encode_stack(const ScratchFolder& folder, std::uint32_t planes, IrisSlide::Encoding encoding,
                          IrisSlide::EncoderProgress& progress, IrisSlide::Effort effort = IrisSlide::EFFORT_DEFAULT,
                          IrisSlide::LayerSize size = SLIDE, std::uint64_t budget = IrisSlide::MEMORY_BUDGET_DEFAULT,
                          std::uint32_t concurrency = std::thread::hardware_concurrency(),
                          IrisSlide::PressureProbe probe = IrisSlide::memory_pressure)
{
    IrisSlide::EncoderDesc desc {.source = folder.path / "stack.dcm", .destination = folder.path,
                                 .memory_budget = budget, .concurrency = concurrency};
    desc.encoding = encoding;
    desc.subsampling = IrisSlide::default_subsampling(encoding);
    desc.effort = effort;
    IrisSlide::Encoder encoder;
    const auto created = IrisSlide::create_encoder(desc, std::make_unique<StackSource>(size, planes), encoder, probe);
    if (created.failed()) return created;
    REQUIRE(IrisSlide::dispatch_encoder(encoder).succeeded());
    progress = wait_for(encoder);
    return created;
}
} // namespace stack_test
