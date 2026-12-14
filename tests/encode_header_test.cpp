//
//  encode_header_test.cpp
//  Iris
//
//  RTM Api_12: the encoder's public surface, include/IrisSlideEncode.hpp, moved from Iris-Headers (2026-12-14) with
//  its case: its named defaults and the types of its fields. The header is included first, so it compiles on its own.
//
#include "IrisSlideEncode.hpp"

#include <filesystem>
#include <optional>
#include <type_traits>

#include <catch2/catch_test_macros.hpp>

TEST_CASE("EncoderDesc carries the caller's attributes and the encoder's named defaults, leaving the encoder its tuning", "[Api_12]") {
    // EncoderSurface_5.6 (decided 2026-11-27): Iris-Slide's encoder is made from an EncoderDesc by
    // create_encoder(const EncoderDesc&, Encoder&). Its attribute pairs are the caller's, with
    // their format and version, as a slide's Metadata reads them back (EncodeSlideInfoAttributes_5.5,
    // decided 2026-11-25), empty, unversioned (0) by default; every other default is a named
    // constant, whose decided value (2026-11-27) is checked here, so a change to it fails.
    STATIC_CHECK(std::is_same_v<decltype(IrisSlide::EncoderDesc::attributes), IrisSlide::Attributes>);
    STATIC_CHECK(std::is_same_v<decltype(IrisSlide::EncoderDesc::source), std::filesystem::path>);
    const IrisSlide::EncoderDesc desc;
    CHECK(desc.attributes.empty());
    CHECK(desc.attributes.type == IrisSlide::METADATA_UNDEFINED);
    CHECK(desc.attributes.version == 0);
    STATIC_CHECK(IrisSlide::QUALITY_DEFAULT == 90);
    STATIC_CHECK(IrisSlide::SUBSAMPLE_DEFAULT == IrisSlide::SUBSAMPLE_422);
    STATIC_CHECK(IrisSlide::MEMORY_BUDGET_DEFAULT == 0);   // 0 asks the encoder for half of physical memory
    STATIC_CHECK(IrisSlide::LAYER_STEP_DEFAULT == 2);
    // EncoderEffort_5.7 (decided 2026-11-27): how hard the encoder works, the fastest by default.
    STATIC_CHECK(IrisSlide::EFFORT_MIN == 0);
    STATIC_CHECK(IrisSlide::EFFORT_MAX == 6);
    STATIC_CHECK(IrisSlide::EFFORT_DEFAULT == IrisSlide::EFFORT_MIN);
    // EncoderTuningInSlide_5.14 (decided 2026-12-12): the tile encoding, its quality and its subsampling are the encoder's
    // tuning, so the header leaves each unset, a value that asks the encoder for its own, as MEMORY_BUDGET_DEFAULT does.
    STATIC_CHECK(IrisSlide::QUALITY_ENCODER_DEFAULT == 0);
    STATIC_CHECK(std::is_same_v<decltype(IrisSlide::EncoderDesc::subsampling), std::optional<IrisSlide::Subsampling>>);
    CHECK(desc.encoding == IrisSlide::TILE_ENCODING_UNDEFINED);
    CHECK(desc.quality == IrisSlide::QUALITY_ENCODER_DEFAULT);
    CHECK_FALSE(desc.subsampling.has_value());
    CHECK(desc.memory_budget == IrisSlide::MEMORY_BUDGET_DEFAULT);
    CHECK(desc.layer_step == IrisSlide::LAYER_STEP_DEFAULT);
    CHECK(desc.effort == IrisSlide::EFFORT_DEFAULT);
    CHECK(desc.concurrency >= 1);   // at least one worker, whatever the machine reports
    // TileWriteOrder_5.15 (decided 2026-12-13): the tiles in row order unless the caller asks for completion order, so a
    // slide is the same bytes every run and a row is one range of the file.
    STATIC_CHECK(std::is_same_v<decltype(IrisSlide::EncoderDesc::write_order), IrisSlide::TileWriteOrder>);
    STATIC_CHECK(IrisSlide::TileWriteOrder::ROW_ORDER != IrisSlide::TileWriteOrder::COMPLETION_ORDER);
    CHECK(desc.write_order == IrisSlide::TileWriteOrder::ROW_ORDER);
    const IrisSlide::EncoderProgress progress;
    CHECK(progress.state == IrisSlide::EncoderState::READY);
}
