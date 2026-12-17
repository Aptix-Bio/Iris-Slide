// Copyright (c) 2026 Aptix Bio
//
// RTM Encode_19, Encode_25, Encode_29
// TensorSimd_45.21: Iris::SIMD's tensor packing, unpacking and drawn values give their scalar formulas' bits on every
// compiled and supported Highway target, at tile lengths whose cells are and are not a whole number of vectors, so the
// kernels' scalar tails are checked too. The references are the formulas the scalar walks computed before the kernels.
#include <cmath>
#include <concepts>
#include <cstdint>
#include <random>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <hwy/highway.h>
#include <hwy/targets.h>

#include "IFE_Bytes.hpp"
#include "IrisSIMDTensor.hpp"
#include "IrisSlideCell.hpp"

namespace {
constexpr std::uint32_t SEED = 45021;
/// Tile lengths, each a multiple of 4: 256 the encoder's; the others leave a cell count no vector width divides.
const std::vector<std::uint32_t> LENGTHS {4, 12, 20, 44, 64, 252, 256};

/// Where value @p at of a tile @p length a side lies in its tensor: the layout's definition, value by value.
std::size_t tensor_index(std::size_t at, std::uint32_t length)
{
    const std::size_t cells = length / 4, pixel = at / 3, x = pixel % length, y = pixel / length;
    const std::size_t channel = ((y % 4) * 4 + x % 4) * 3 + at % 3;
    return (channel * cells + y / 4) * cells + x / 4;
}

std::vector<std::uint8_t> random_bytes(std::size_t count, std::mt19937& random)
{
    std::uniform_int_distribution<int> byte(0, 255);
    std::vector<std::uint8_t> bytes(count);
    for (auto& b : bytes) b = static_cast<std::uint8_t>(byte(random));
    return bytes;
}

/// Runs @p each once on every compiled and supported target, the dispatch forced to it.
template <class Each>
    requires std::invocable<Each&>
void on_every_target(Each&& each)
{
    const std::vector<std::int64_t> targets = hwy::SupportedAndGeneratedTargets();
    REQUIRE_FALSE(targets.empty());
    for (const std::int64_t target : targets) {
        hwy::SetSupportedTargetsForTest(target);
        INFO("target " << hwy::TargetName(target));
        CHECK(std::string(Iris::SIMD::tensor_target_name()) == hwy::TargetName(target));
        each();
    }
    hwy::SetSupportedTargetsForTest(0);   // back to the CPU's own targets
}
} // namespace

TEST_CASE("A tile packs into the model's tensor as v / 255 in float32 and binary16, the scalar bits on every target", "[Encode_19][Encode_29]")
{
    std::mt19937 random(SEED);
    on_every_target([&random] {
        for (const std::uint32_t length : LENGTHS) {
            INFO(length << " pixels a side");
            const std::size_t bytes = std::size_t{length} * length * 3;
            const std::vector<std::uint8_t> tile = random_bytes(bytes, random);
            std::vector<float> f32(bytes, -1.0F), f32_reference(bytes);
            std::vector<std::uint16_t> f16(bytes, 0xFFFF), f16_reference(bytes);
            for (std::size_t at = 0; at < bytes; ++at) {
                const float unit = static_cast<float>(tile[at]) / 255.0F;
                f32_reference[tensor_index(at, length)] = unit;
                f16_reference[tensor_index(at, length)] = Iris::File::float_to_half(unit);
            }
            Iris::SIMD::tile_to_tensor_f32(tile.data(), length, f32.data());
            Iris::SIMD::tile_to_tensor_f16(tile.data(), length, f16.data());
            CHECK(f32 == f32_reference);
            CHECK(f16 == f16_reference);
        }
    });
}

TEST_CASE("A tile's binary16 corrections unpack to float32 in RGB order, the scalar bits on every target, and say whether all are finite",
          "[Encode_29]")
{
    std::mt19937 random(SEED + 1);
    std::uniform_real_distribution<float> correction(-0.5F, 0.5F);
    on_every_target([&random, &correction] {
        for (const std::uint32_t length : LENGTHS) {
            INFO(length << " pixels a side");
            const std::size_t bytes = std::size_t{length} * length * 3;
            std::vector<std::uint16_t> tensor(bytes);
            for (auto& half : tensor) half = Iris::File::float_to_half(correction(random));
            std::vector<float> tile(bytes, 7.0F), reference(bytes);
            for (std::size_t at = 0; at < bytes; ++at) reference[at] = Iris::File::half_to_float(tensor[tensor_index(at, length)]);
            CHECK(Iris::SIMD::tensor_f16_to_tile(tensor.data(), length, tile.data()));
            CHECK(tile == reference);
            // A correction that is not finite, first in the tensor and last, is reported.
            for (const std::size_t at : {std::size_t{0}, bytes - 1}) {
                std::vector<std::uint16_t> broken = tensor;
                broken[at] = 0x7C00;   // binary16 infinity
                CHECK_FALSE(Iris::SIMD::tensor_f16_to_tile(broken.data(), length, tile.data()));
                broken[at] = 0x7E00;   // binary16 NaN
                CHECK_FALSE(Iris::SIMD::tensor_f16_to_tile(broken.data(), length, tile.data()));
            }
        }
    });
}

TEST_CASE("Drawn values and their squared error equal Model::drawn_value's on every target, halves rounded away from zero",
          "[Encode_25]")
{
    std::mt19937 random(SEED + 2);
    std::uniform_real_distribution<float> correction(-0.3F, 0.3F);
    std::uniform_real_distribution<double> entry(-20.0, 20.0);
    on_every_target([&random, &correction, &entry] {
        for (const std::size_t count : {std::size_t{1}, std::size_t{7}, std::size_t{48}, std::size_t{767}, std::size_t{768}}) {
            INFO(count << " values");
            const std::vector<std::uint8_t> decoded = random_bytes(count, random), source = random_bytes(count, random);
            std::vector<float> corrections(count);
            std::vector<double> entries(count);
            for (auto& c : corrections) c = correction(random);
            for (auto& e : entries) e = entry(random);
            // Values that land on a half, below 0 and above 255, so the rounding and the clamp are each taken.
            corrections[0] = 0.0F;
            entries[0] = 0.5;
            if (count > 1) entries[1] = -400.0;
            if (count > 2) entries[2] = 400.0;
            if (count > 3) entries[3] = 2.5;
            for (const bool with_entries : {false, true}) {
                INFO("entries " << with_entries);
                std::vector<std::uint8_t> drawn(count, 0), reference(count);
                std::uint64_t squared = 0;
                for (std::size_t at = 0; at < count; ++at) {
                    reference[at] = IrisSlide::Model::drawn_value(decoded[at], static_cast<double>(corrections[at]), with_entries ? entries[at] : 0.0);
                    const int error = int{reference[at]} - int{source[at]};
                    squared += static_cast<std::uint64_t>(error * error);
                }
                const double* given = with_entries ? entries.data() : nullptr;
                CHECK(Iris::SIMD::drawn_values(decoded.data(), corrections.data(), given, source.data(), drawn.data(), count) == squared);
                CHECK(drawn == reference);
                CHECK(Iris::SIMD::drawn_values(decoded.data(), corrections.data(), given, nullptr, drawn.data(), count) == 0);
                CHECK(Iris::SIMD::drawn_values(decoded.data(), corrections.data(), given, source.data(), nullptr, count) == squared);
            }
        }
    });
}
