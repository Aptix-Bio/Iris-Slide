//
//  IrisSlideEncoderOptions.hpp
//  Iris
//
//  The encoder's options as a caller types them, read once for the command line and the Python
//  module, so the two accept the same text and refuse it with the same words.
//
//  Each option that is a word (the tile encoding, the reference model's precision, the chroma
//  subsampling) has one table of word and enumerator, with a function from the word to the value,
//  which throws naming text it does not know, and one from the value back to the word. The defaults
//  that depend on another option (default_precision, default_subsampling) and the quality range sit
//  beside them, and `narrowed` refuses a number too large for the field it fills.
//
#ifndef IrisSlideEncoderOptions_hpp
#define IrisSlideEncoderOptions_hpp

#include <algorithm>
#include <array>
#include <cstddef>
#include <concepts>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>

#include "IrisSlideEncoderCipher.hpp"
#include "IrisSlideTypes.hpp"

namespace IrisSlide {
// RTM Encode_09, Bindings_01
/// The quality range every tile encoding takes: JPEG's own scale, and AV1's mapped onto libaom's
/// quantizer (IrisSlideAv1Tiles.hpp).
constexpr int QUALITY_MIN = 1, QUALITY_MAX = 100;
/// A tile encoding the encoder writes and the word callers type for it, which is also the
/// encoding's word in the file name <source stem>.<word>.iris.
struct EncodingName {
    std::string_view name;
    Encoding         encoding;
};
/// Every tile encoding the encoder writes; adding one is a row here and a case in the encoder's
/// compress_tile.
constexpr std::array<EncodingName, 2> ENCODING_NAMES {{
    {"jpeg", TILE_ENCODING_JPEG},
    {"av1",  TILE_ENCODING_AV1},    // D22, Av1TileEncode_27
}};

/// The encoding @p text names; throws std::invalid_argument naming the text otherwise.
inline Encoding encoding_of (std::string_view text)
{
    for (const auto& row : ENCODING_NAMES)
        if (row.name == text) return row.encoding;
    throw std::invalid_argument("encoding \"" + std::string(text) + "\" is not jpeg or av1");
}

// RTM Encode_35: the tiers' names, as the command line, the Python binding and the encode's log give them.
inline const char* tier_name (EncodeTier tier) noexcept
{
    switch (tier) {
        case EncodeTier::FIRST_THAT_STARTS: return "first";
        case EncodeTier::PARENT:            return "parent";
        case EncodeTier::VULKAN:            return "vulkan";
        case EncodeTier::CPU:               return "cpu";
    }
    return "unknown";
}
/// The tier @p text names; throws std::invalid_argument naming any other.
inline EncodeTier tier_of (std::string_view text)
{
    for (const EncodeTier tier : {EncodeTier::FIRST_THAT_STARTS, EncodeTier::PARENT, EncodeTier::VULKAN, EncodeTier::CPU})
        if (text == tier_name(tier)) return tier;
    throw std::invalid_argument("tier \"" + std::string(text) + "\" is not first, parent, vulkan or cpu");
}

// RTM Encode_12 (TileWriteOrder_5.15): the write order's names, as the command line takes them.
inline TileWriteOrder write_order_of (std::string_view text)
{
    if (text == "row") return TileWriteOrder::ROW_ORDER;
    if (text == "completion") return TileWriteOrder::COMPLETION_ORDER;
    throw std::invalid_argument("write order \"" + std::string(text) + "\" is not row or completion");
}

// RTM Encode_20
/// The reference model's precision and the word callers type for it, which the encode's log also
/// writes (D41).
struct PrecisionName {
    std::string_view name;
    ModelPrecision   precision;
};
/// Every precision the reference model takes, in the enumeration's order.
constexpr std::array<PrecisionName, 2> PRECISION_NAMES {{
    {"fp16",  ModelPrecision::MODEL_FP16},
    {"uint8", ModelPrecision::MODEL_UINT8},
}};

/// The precision @p text names; throws std::invalid_argument naming the text otherwise.
inline ModelPrecision precision_of (std::string_view text)
{
    for (const auto& row : PRECISION_NAMES)
        if (row.name == text) return row.precision;
    throw std::invalid_argument("precision \"" + std::string(text) + "\" is not fp16 or uint8");
}
/// The table holds one row a precision, in the enumeration's order, so a precision is its row's index.
static_assert(std::ranges::all_of(PRECISION_NAMES, [](const PrecisionName& row) {
    return static_cast<std::size_t>(row.precision) == static_cast<std::size_t>(&row - PRECISION_NAMES.data());
}));
/// The precision an encode of @p planes focal planes takes when the caller names none (OrtInference_45.14,
/// decided 2026-12-11): the quantized model for one plane, whose integer inference gives the same slide on every
/// machine; fp16 for a Z-stack, whose model is quantized on its in-focus plane and corrects the other planes
/// better in fp16 (measured that day on the 5-plane golden: plane 0 read 0.08 dB below decoded with uint8).
// RTM Encode_20
constexpr ModelPrecision default_precision (std::uint32_t planes) noexcept
{
    return planes > 1 ? ModelPrecision::MODEL_FP16 : ModelPrecision::MODEL_UINT8;
}
/// The word callers type for @p precision.
constexpr std::string_view precision_name (ModelPrecision precision) noexcept
{
    return PRECISION_NAMES.at(static_cast<std::size_t>(precision)).name;
}

/// A chroma subsampling and the name callers type for it.
struct SubsamplingName {
    std::string_view name;
    Subsampling      subsampling;
};
/// Every subsampling the encoder writes, by name. Each row states its enumerator, so the table
/// holds whatever numbering Iris-Headers gives them.
constexpr std::array<SubsamplingName, 3> SUBSAMPLING_NAMES {{
    {"444", SUBSAMPLE_444},
    {"422", SUBSAMPLE_422},
    {"420", SUBSAMPLE_420},
}};

/// The subsampling @p text names; throws std::invalid_argument naming the text otherwise.
inline Subsampling subsampling_of (std::string_view text)
{
    for (const auto& row : SUBSAMPLING_NAMES)
        if (row.name == text) return row.subsampling;
    throw std::invalid_argument("subsampling \"" + std::string(text) + "\" is not 444, 422 or 420");
}

/// The name a caller types for @p subsampling; throws std::invalid_argument for one with no row.
inline std::string_view subsampling_name (Subsampling subsampling)
{
    for (const auto& row : SUBSAMPLING_NAMES)
        if (row.subsampling == subsampling) return row.name;
    throw std::invalid_argument("subsampling " + std::to_string(int(subsampling)) + " has no name");
}

/// The word callers type for an encoding the encoder writes, which names it in the file name;
/// throws std::invalid_argument for any other.
inline std::string_view encoding_word (Encoding encoding)
{
    for (const auto& row : ENCODING_NAMES)
        if (row.encoding == encoding) return row.name;
    throw std::invalid_argument("tile encoding " + std::to_string(int(encoding)) + " is not one the encoder writes");
}

/// The subsampling an encode of @p encoding takes when the caller names none: the encoder's
/// default for JPEG, and 4:2:0 for AV1, the only chroma its tiles carry (D22).
inline Subsampling default_subsampling (Encoding encoding) noexcept
{
    return encoding == TILE_ENCODING_AV1 ? SUBSAMPLE_420 : SUBSAMPLE_DEFAULT;
}

// RTM Encode_30 (CommandDefaults_45.34)
/// The encoder's tuning, which Iris-Headers' EncoderDesc leaves unset (decided 2026-12-12 by the maintainer: the
/// tuning is Iris-Slide's): AV1 tiles at quality 80, for every caller of create_encoder, the command line and Python.
constexpr Encoding ENCODER_ENCODING_DEFAULT = TILE_ENCODING_AV1;
constexpr Quality  ENCODER_QUALITY_DEFAULT  = 80;

/// @p desc with the encoder's own value in each field it leaves unset: ENCODER_ENCODING_DEFAULT for
/// TILE_ENCODING_UNDEFINED, ENCODER_QUALITY_DEFAULT for QUALITY_ENCODER_DEFAULT, and default_subsampling of the
/// encoding for an empty subsampling. A field the caller named is kept, to be checked as given.
inline EncoderDesc with_encoder_defaults (EncoderDesc desc)
{
    if (desc.encoding == TILE_ENCODING_UNDEFINED) desc.encoding = ENCODER_ENCODING_DEFAULT;
    if (desc.quality == QUALITY_ENCODER_DEFAULT) desc.quality = ENCODER_QUALITY_DEFAULT;
    if (!desc.subsampling) desc.subsampling = default_subsampling(desc.encoding);
    return desc;
}

/// @p value as T, refused naming @p what when T cannot hold it, so a large number is never
/// wrapped into one the encoder accepts (65626 as a 16-bit quality is 90). It throws
/// std::invalid_argument, which Python's binding raises as ValueError; pybind11 would raise
/// std::out_of_range as IndexError, the error for a sequence index.
template <std::unsigned_integral T>
T narrowed (std::uint64_t value, std::string_view what)
{
    if (value > std::numeric_limits<T>::max())
        throw std::invalid_argument(std::string(what) + " " + std::to_string(value) + " is above " +
                                std::to_string(std::numeric_limits<T>::max()));
    return static_cast<T>(value);
}
} // END IRIS SLIDE NAMESPACE
#endif /* IrisSlideEncoderOptions_hpp */
