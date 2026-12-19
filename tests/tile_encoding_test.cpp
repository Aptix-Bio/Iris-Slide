// Copyright (c) 2026 Aptix Bio
//
// RTM Decode_09, Decode_13
// Decided 2026-11-25: tile encoding 3 is TILE_ENCODING_AV1, a bare AV1 sequence in the Low Overhead
// Bitstream Format, and the AVIF tile encoding is removed. The codec context decodes it
// (Av1TileDecode_5.4; av1_decode_test.cpp covers the decode) and leaves its encode to the encoder.
#include <array>
#include <cstdint>
#include <string>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "IrisSlidePriv.hpp"
#include "encoder_test_support.hpp"

using Catch::Matchers::ContainsSubstring;

namespace {
// An AV1 temporal delimiter OBU: header byte 0x12 (obu_type 2, obu_has_size_field set) and
// obu_size 0: a stream that is valid so far and holds no frame.
constexpr std::array<std::uint8_t, 2> AV1_TEMPORAL_DELIMITER {0x12, 0x00};
constexpr std::uint32_t TILE_SIDE = 256;
constexpr std::uint32_t RGBA_BYTES = 4;
}

TEST_CASE("A tile declared TILE_ENCODING_AV1 reaches the AV1 decoder, which refuses a stream with no frame",
          "[Decode][Decode_09]")
{
    const IrisSlide::Context_t context {IrisSlide::ContextCreateInfo {}};
    const Iris::Buffer stream = Iris::Wrap_weak_buffer_fom_data
        (AV1_TEMPORAL_DELIMITER.data(), AV1_TEMPORAL_DELIMITER.size());
    REQUIRE_THROWS_WITH(context.decompress_tile({
                            .compressed     = stream,
                            .desiredFormat  = Iris::FORMAT_R8G8B8A8,
                            .encoding       = IrisSlide::TILE_ENCODING_AV1,
                        }),
                        ContainsSubstring("AV1 tile") && ContainsSubstring("0 frames"));
}

TEST_CASE("A tile requested as TILE_ENCODING_AV1 is refused on encode, naming the encoding",
          "[Encode][Decode_09]")
{
    const IrisSlide::Context_t context {IrisSlide::ContextCreateInfo {}};
    const Iris::Buffer pixels = Iris::Create_strong_buffer(TILE_SIDE * TILE_SIDE * RGBA_BYTES);
    REQUIRE_THROWS_WITH(context.compress_tile({
                            .pixelArray = pixels,
                            .format     = Iris::FORMAT_R8G8B8A8,
                            .encoding   = IrisSlide::TILE_ENCODING_AV1,
                        }),
                        ContainsSubstring("TILE_ENCODING_AV1"));
}

// BlockReadsRemoved_31.2. Decided 2026-11-28: no file stores a GPU block encoding, so Iris-Slide
// reads JPEG and AV1 tiles alone, and a tile table declaring any other value, the former 4 and 5
// included, is refused as an encoding Iris-Slide does not read, naming the value.
namespace {
// The refusal comes before the stream is read, so its content only has to be non-empty.
constexpr std::array<std::uint8_t, 1> ANY_STREAM {0x00};
}

TEST_CASE("A tile declared in an encoding Iris-Slide does not read is refused on decode and on encode, "
          "naming its value", "[Decode][Encode][Decode_13]")
{
    const IrisSlide::Encoding unread = GENERATE(from_range(encoder_test::UNREAD_ENCODINGS));
    const std::string named = encoder_test::unread_encoding_name(unread);
    const IrisSlide::Context_t context {IrisSlide::ContextCreateInfo {}};
    const Iris::Buffer stream = Iris::Wrap_weak_buffer_fom_data(ANY_STREAM.data(), ANY_STREAM.size());
    REQUIRE_THROWS_WITH(context.decompress_tile({
                            .compressed     = stream,
                            .desiredFormat  = Iris::FORMAT_R8G8B8A8,
                            .encoding       = unread,
                        }),
                        ContainsSubstring(named) && ContainsSubstring("does not read"));
    const Iris::Buffer pixels = Iris::Create_strong_buffer(TILE_SIDE * TILE_SIDE * RGBA_BYTES);
    REQUIRE_THROWS_WITH(context.compress_tile({
                            .pixelArray = pixels,
                            .format     = Iris::FORMAT_R8G8B8A8,
                            .encoding   = unread,
                        }),
                        ContainsSubstring(named) && ContainsSubstring("does not read"));
}
