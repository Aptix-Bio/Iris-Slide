// The cipher encoder's test fixtures, shared by IrisSlideTests and IrisSlideDeviceHookTests: a source of tissue
// and glass, and a stub model's bytes.
#ifndef IrisSlideTestTissueSource_hpp
#define IrisSlideTestTissueSource_hpp
#include <cstdint>
#include <span>
#include <vector>

#include "IrisSlideEncoder.hpp"
#include "IrisSlideSource.hpp"

namespace encoder_test {
/// A stub model's bytes: a slide carries them, and the tests read them back only to compare.
inline const std::vector<std::uint8_t> STUB_ONNX {0x08, 0x0A, 0x12, 0x04, 'm', 'o', 'c', 'k'};

/// A slide of tissue-like texture on its left half and white glass on its right.
class TissueSource final : public IrisSlide::Source {
public:
    explicit TissueSource(IrisSlide::LayerSize size, bool glass_only = false) : _size(size), _glass_only(glass_only) {}
    IrisSlide::LayerSize size() const noexcept override { return _size; }
    const IrisSlide::SourceMeasurements& measurements() const noexcept override { return _measurements; }
    std::uint32_t planes() const noexcept override { return 1; }
    std::uint64_t read_scratch_bytes() const noexcept override { return 0; }
    void read_tile(std::uint32_t x, std::uint32_t y, std::span<std::uint8_t> rgba) override
    {
        for (std::uint32_t row = 0; row < IrisSlide::RECUT_TILE; ++row)
            for (std::uint32_t column = 0; column < IrisSlide::RECUT_TILE; ++column) {
                const std::uint64_t gx = std::uint64_t{x} * IrisSlide::RECUT_TILE + column, gy = std::uint64_t{y} * IrisSlide::RECUT_TILE + row;
                auto* px = &rgba[(std::size_t{row} * IrisSlide::RECUT_TILE + column) * 4];
                const bool tissue = !_glass_only && gx < _size.width / 2 && gy < _size.height;
                const auto stain = [gx, gy](std::uint64_t a, std::uint64_t b, std::uint64_t base) {
                    return static_cast<std::uint8_t>(base + ((gx * a + gy * b) % 37) + ((gx / 7 + gy / 5) % 23) * 2);
                };
                px[0] = tissue ? stain(3, 5, 120) : 0xF4;
                px[1] = tissue ? stain(7, 2, 60) : 0xF4;
                px[2] = tissue ? stain(4, 9, 130) : 0xF6;
                px[3] = 0xFF;
            }
    }
private:
    IrisSlide::LayerSize _size;
    bool _glass_only;
    IrisSlide::SourceMeasurements _measurements {.microns_per_pixel = 0.25, .magnification = 40.0};
};
} // namespace encoder_test
#endif /* IrisSlideTestTissueSource_hpp */
