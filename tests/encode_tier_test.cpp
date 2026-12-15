//
//  encode_tier_test.cpp
//  Iris
//
//  RTM Encode_35 (EncodeTiers_47.11): where an encode makes its one-plane AV1 tiles, EncoderDesc::tier: its names, a tier
//  this build does not carry refused by name, and the tier taken written to the encode's log. These tests' build carries
//  neither a parent build's device nor the open build's Vulkan video encoder, so the CPU's is the one that starts; the
//  parent's tier is tested where its hooks are built (device_hooks_test.cpp).
//  RTM Encode_33 (TissueWeighted_47.7): a pixel's tissue weight.
//  RTM Encode_37: the open build's choice of a memory type (IrisSlideVulkanOwned.hpp), over properties built here, so
//  every cell runs it, with or without a Vulkan device.
//
#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "IrisSlideEncoder.hpp"
#include "IrisSlideEncoderOptions.hpp"
#include "IrisSlideModel.hpp"
#include "IrisSlideVulkanOwned.hpp"
#include "encoder_log.hpp"
#include "encoder_test_support.hpp"
#include "tissue_source.hpp"

namespace {
using IrisSlide::EncodeTier;
constexpr std::uint32_t TILE = IrisSlide::RECUT_TILE;
/// A slide of 6 x 4 tiles, stored as frames a tile wide, of one focal plane or of `planes`.
std::unique_ptr<encoder_test::TissueSource> framed_source(std::uint32_t planes = 1)
{
    return std::make_unique<encoder_test::TissueSource>(IrisSlide::LayerSize {.width = 6 * TILE, .height = 4 * TILE},
                                                        encoder_test::TissueSource::Stored {.frame_side = TILE, .planes = planes});
}
IrisSlide::EncoderDesc av1_desc(const encoder_test::ScratchFolder& folder, EncodeTier tier)
{
    return {.source = folder.path / "tissue.dcm", .destination = folder.path, .encoding = IrisSlide::TILE_ENCODING_AV1, .quality = 80,
            .subsampling = IrisSlide::SUBSAMPLE_420, .concurrency = 4, .tier = tier};
}
} // namespace

TEST_CASE("A tier is named first, parent, vulkan or cpu, and any other name is refused naming it", "[Encode_35]")
{
    for (const EncodeTier tier : {EncodeTier::FIRST_THAT_STARTS, EncodeTier::PARENT, EncodeTier::VULKAN, EncodeTier::CPU})
        CHECK(IrisSlide::tier_of(IrisSlide::tier_name(tier)) == tier);
    CHECK(std::string(IrisSlide::tier_name(EncodeTier::FIRST_THAT_STARTS)) == "first");
    CHECK_THROWS_WITH(IrisSlide::tier_of("gpu"), Catch::Matchers::Equals("tier \"gpu\" is not first, parent, vulkan or cpu"));
    CHECK(IrisSlide::EncoderDesc {}.tier == EncodeTier::FIRST_THAT_STARTS);   // the fastest the build carries, by default
}

TEST_CASE("A tier this build does not carry is refused by name before the source is read", "[Encode_35]")
{
    encoder_test::ScratchFolder folder;
    IrisSlide::Encoder encoder;
    const Iris::Result parent = IrisSlide::create_encoder(av1_desc(folder, EncodeTier::PARENT), {.samples = 8}, framed_source(), encoder);
    CHECK(parent.failed());
    CHECK(parent.message.find("the parent tier is refused: this build carries no parent build's device") != std::string::npos);
    const Iris::Result vulkan = IrisSlide::create_encoder(av1_desc(folder, EncodeTier::VULKAN), {.samples = 8}, framed_source(), encoder);
    CHECK(vulkan.failed());
    CHECK(vulkan.message.find("the vulkan tier is refused: this build carries no Vulkan video encoder") != std::string::npos);
    CHECK_FALSE(encoder);
}

TEST_CASE("An encode takes the CPU's tier where no faster one starts, or where it asks for the CPU's, and its log names it", "[Encode_35]")
{
    for (const EncodeTier tier : {EncodeTier::FIRST_THAT_STARTS, EncodeTier::CPU}) {
        encoder_test::ScratchFolder folder;
        IrisSlide::Encoder encoder;
        const Iris::Result created = IrisSlide::create_encoder(av1_desc(folder, tier), {.model = IrisSlide::EncoderModel::MODEL_NONE}, framed_source(), encoder);
        INFO(created.message);
        REQUIRE(created.succeeded());
        REQUIRE(IrisSlide::dispatch_encoder(encoder).succeeded());
        const IrisSlide::EncoderProgress progress = encoder_test::wait_for(encoder);
        INFO(progress.error);
        REQUIRE(progress.state == IrisSlide::EncoderState::DONE);
        const encoder_test::LogLines lines = encoder_test::read_log(folder.path / "tissue.av1.log");
        CHECK(encoder_test::value_of(lines, "tier") == "cpu");
        // No faster tier was passed over: none is built.
        CHECK(std::ranges::find(lines, "tier_fallback", &encoder_test::LogLines::value_type::first) == lines.end());
    }
}

TEST_CASE("A pixel's tissue weight is its opacity: 255 less its darkest channel, 0 for white and 255 for black", "[Encode_33]")
{
    STATIC_CHECK(IrisSlide::Model::tissue_weight(255, 255, 255) == 0);
    STATIC_CHECK(IrisSlide::Model::tissue_weight(0, 0, 0) == IrisSlide::Model::TISSUE_WEIGHT_MAX);
    STATIC_CHECK(IrisSlide::Model::tissue_weight(200, 120, 180) == 135);   // the darkest channel sets it, whichever it is
    STATIC_CHECK(IrisSlide::Model::tissue_weight(120, 200, 180) == 135);
    STATIC_CHECK(IrisSlide::Model::tissue_weight(200, 180, 120) == 135);
    STATIC_CHECK(IrisSlide::Model::TISSUE_WEIGHT_SCALE * float(IrisSlide::Model::TISSUE_WEIGHT_MAX) == 1.0F);
}

namespace {
using IrisSlide::MemoryFlags;
constexpr std::uint32_t STAND_IN_TYPES = 4;
// Every one of the stand-in's memory types allowed, as a resource's memoryTypeBits names them, one bit a type.
constexpr std::uint32_t EVERY_TYPE = (1U << STAND_IN_TYPES) - 1;

/// A type's property flags as a device reports them, Vulkan's bits.
constexpr std::uint32_t reported (MemoryFlags flags) noexcept { return static_cast<std::uint32_t>(flags); }

struct StandInType {
    std::uint32_t propertyFlags = 0;
};
struct StandInProperties {
    std::uint32_t                memoryTypeCount = 0;
    std::array<StandInType, STAND_IN_TYPES> memoryTypes {};
};
} // namespace

TEST_CASE("A memory type is the first allowed one with the required flags, one with the preferred flags too first, and none where no allowed type has the required flags", "[Encode_37]")
{
    // Type 1 has the required flags alone, type 2 the preferred flag as well, type 3 the preferred flag without coherence.
    const StandInProperties types {STAND_IN_TYPES, {{{reported(MemoryFlags::DEVICE_LOCAL)},
                                                     {reported(MemoryFlags::HOST_VISIBLE | MemoryFlags::HOST_COHERENT)},
                                                     {reported(MemoryFlags::HOST_VISIBLE | MemoryFlags::HOST_COHERENT | MemoryFlags::HOST_CACHED)},
                                                     {reported(MemoryFlags::HOST_VISIBLE | MemoryFlags::HOST_CACHED)}}}};
    constexpr MemoryFlags READ_BACK = MemoryFlags::HOST_VISIBLE | MemoryFlags::HOST_COHERENT;
    const std::uint32_t without_type_2 = EVERY_TYPE & ~(1U << 2);

    CHECK(IrisSlide::memory_type_of(types, EVERY_TYPE, READ_BACK, MemoryFlags::HOST_CACHED) == std::optional<std::uint32_t> {2});
    CHECK(IrisSlide::memory_type_of(types, without_type_2, READ_BACK, MemoryFlags::HOST_CACHED) == std::optional<std::uint32_t> {1});
    CHECK(IrisSlide::memory_type_of(types, 1U << 3, MemoryFlags::HOST_VISIBLE, MemoryFlags::HOST_CACHED) == std::optional<std::uint32_t> {3});
    CHECK_FALSE(IrisSlide::memory_type_of(types, EVERY_TYPE, MemoryFlags::DEVICE_LOCAL | MemoryFlags::HOST_VISIBLE, MemoryFlags::NONE).has_value());

    // Types past the device's count are never chosen, whatever the array holds.
    const StandInProperties two_types {2, types.memoryTypes};
    CHECK(IrisSlide::memory_type_of(two_types, EVERY_TYPE, READ_BACK, MemoryFlags::HOST_CACHED) == std::optional<std::uint32_t> {1});
}
