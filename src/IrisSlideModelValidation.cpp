/**
 * @file IrisSlideModelValidation.cpp
 * @brief A trained network run through ONNX Runtime before the encoder embeds it (NetworkTraining_32).
 *
 * RTM Encode_24
 *
 * The Iris Slide Encoder is licensed under the MIT software license.
 */
#include "IrisSlideModelValidation.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include <onnxruntime_cxx_api.h>

#include "IrisSlideNetwork.hpp"

namespace IrisSlide {
namespace {
constexpr std::int64_t  CONTRACT_CHANNELS = Network::OUTPUTS;   ///< a 4 x 4 cell's RGB: MODEL_CONTRACT_RGB_CORRECTIONS
using Network::CELL_SIDE;
using Network::CHANNELS;   ///< red, green and blue
constexpr std::size_t   SAMPLES_RUN = 4;

[[noreturn]] void refuse (const std::string& why)
{
    throw std::runtime_error("the slide's network does not run in ONNX Runtime: " + why);
}

Ort::Env& environment ()
{
    static Ort::Env made(ORT_LOGGING_LEVEL_WARNING, "iris-slide-validation");
    return made;
}

/// The contract's check of one of the model's tensors: its name, fp16, rank 4, 48 channels, and its
/// spatial dimensions named (-1) or the tile's cells.
void check_tensor (const std::string& role, const std::string& expected, const std::string& name, const Ort::TypeInfo& type,
                   std::int64_t cells)
{
    if (name != expected) refuse("its " + role + " is named \"" + name + "\"; the contract names it \"" + expected + "\"");
    if (type.GetONNXType() != ONNX_TYPE_TENSOR) refuse("its " + role + " \"" + name + "\" is not a tensor");
    const auto info = type.GetTensorTypeAndShapeInfo();
    if (info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16)
        refuse("its " + role + " \"" + name + "\" is of element type " + std::to_string(int(info.GetElementType())) + "; the contract's is fp16");
    const std::vector<std::int64_t> shape = info.GetShape();
    if (shape.size() != 4) refuse("its " + role + " \"" + name + "\" has rank " + std::to_string(shape.size()) + "; the contract's is 4");
    if (shape[1] != CONTRACT_CHANNELS) refuse("its " + role + " \"" + name + "\" has " + std::to_string(shape[1]) + " channels; the contract's are 48");
    for (const std::size_t axis : {std::size_t{2}, std::size_t{3}})
        if (shape[axis] != -1 && shape[axis] != cells)
            refuse("its " + role + " \"" + name + "\" is " + std::to_string(shape[axis]) + " cells across; a tile of this slide is " + std::to_string(cells));
}

/// Where value @p at of an RGB8 tile @p length a side (pixel at / 3 in row order, channel at % 3)
/// lies in the contract's [1, 48, cells, cells] layout: channel (r * 4 + c) * 3 + ch of the cell
/// holding pixel (r, c), then the cell's row and column.
std::size_t contract_index (std::size_t at, std::uint32_t length) noexcept
{
    const std::size_t cells = length / CELL_SIDE, pixel = at / CHANNELS, x = pixel % length, y = pixel / length;
    const std::size_t channel = ((y % CELL_SIDE) * CELL_SIDE + x % CELL_SIDE) * CHANNELS + at % CHANNELS;
    return (channel * cells + y / CELL_SIDE) * cells + x / CELL_SIDE;
}

/// @p decoded (RGB8, row order) as the contract's input: [1, 48, cells, cells] fp16, each value / 255.
std::vector<Ort::Float16_t> input_of (std::span<const std::uint8_t> decoded, std::uint32_t length)
{
    std::vector<Ort::Float16_t> input(decoded.size());
    for (std::size_t at = 0; at < decoded.size(); ++at)
        input[contract_index(at, length)] = Ort::Float16_t::FromBits(Iris::File::float_to_half(static_cast<float>(decoded[at]) / Network::EIGHT_BIT));
    return input;
}

/// The largest difference between ONNX Runtime's @p corrections, in the contract's layout, and the
/// model's own inference @p own (RGB in row order, empty when the model came without one), refusing
/// a correction that is not finite.
float largest_difference (const Ort::Float16_t* corrections, std::span<const float> own, std::uint32_t length)
{
    float largest = 0.F;
    for (std::size_t at = 0; at < Network::tile_bytes(length); ++at) {
        const float value = Iris::File::half_to_float(corrections[contract_index(at, length)].val);
        if (!std::isfinite(value)) refuse("a correction it gives is not finite");
        if (!own.empty()) largest = std::max(largest, std::abs(value - own[at]));
    }
    return largest;
}
} // namespace

ModelValidation validate_model (const NetworkModel& model, std::span<const NetworkSample> samples, std::uint32_t tile_length)
{
    if (model.onnx.empty()) refuse("it has no bytes");
    if (tile_length == 0 || tile_length % CELL_SIDE != 0) refuse("a tile length of " + std::to_string(tile_length) + ", which 4 x 4 cells do not divide");
    const auto cells = static_cast<std::int64_t>(Network::cells_across(tile_length));
    std::optional<Ort::Session> session;
    try {
        Ort::SessionOptions options;
        options.SetIntraOpNumThreads(1);
        session.emplace(environment(), model.onnx.data(), model.onnx.size(), options);
    } catch (const Ort::Exception& e) {
        refuse(std::string("it does not load: ") + e.what());
    }
    Ort::AllocatorWithDefaultOptions allocator;
    if (session->GetInputCount() != 1 || session->GetOutputCount() != 1)
        refuse("it has " + std::to_string(session->GetInputCount()) + " inputs and " + std::to_string(session->GetOutputCount()) +
               " outputs; the contract's are one each");
    const std::string input_name = session->GetInputNameAllocated(0, allocator).get();
    const std::string output_name = session->GetOutputNameAllocated(0, allocator).get();
    check_tensor("input", "tiles", input_name, session->GetInputTypeInfo(0), cells);
    check_tensor("output", "corrections", output_name, session->GetOutputTypeInfo(0), cells);

    ModelValidation found;
    const Ort::MemoryInfo memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    const std::array<std::int64_t, 4> shape {1, CONTRACT_CHANNELS, cells, cells};
    const char* inputs[] = {input_name.c_str()};
    const char* outputs[] = {output_name.c_str()};
    std::vector<float> own(Network::tile_bytes(tile_length));
    for (std::size_t at = 0; at < std::min(samples.size(), SAMPLES_RUN); ++at) {
        std::vector<Ort::Float16_t> input = input_of(samples[at].decoded, tile_length);
        Ort::Value tensor = Ort::Value::CreateTensor<Ort::Float16_t>(memory, input.data(), input.size(), shape.data(), shape.size());
        std::vector<Ort::Value> ran;
        try {
            ran = session->Run(Ort::RunOptions {nullptr}, inputs, &tensor, 1, outputs, 1);
        } catch (const Ort::Exception& e) {
            refuse(std::string("it does not run on a ") + std::to_string(tile_length) + "-pixel tile: " + e.what());
        }
        const auto shape_out = ran.front().GetTensorTypeAndShapeInfo().GetShape();
        if (shape_out != std::vector<std::int64_t>(shape.begin(), shape.end()))
            refuse("its corrections for a tile of " + std::to_string(cells) + " x " + std::to_string(cells) + " cells are not [1, 48, " +
                   std::to_string(cells) + ", " + std::to_string(cells) + "]");
        if (model.correct) {
            const Result inferred = model.correct(samples[at].decoded, tile_length, own);
            if (inferred.failed()) refuse("its own inference failed: " + inferred.message);
        }
        const std::span<const float> own_view = model.correct ? std::span<const float>(own) : std::span<const float>();
        found.largest_difference = std::max(found.largest_difference,
                                            largest_difference(ran.front().GetTensorData<Ort::Float16_t>(), own_view, tile_length));
        ++found.samples;
    }
    if (found.largest_difference > MODEL_AGREEMENT)
        refuse("its corrections differ from its own inference by up to " + std::to_string(found.largest_difference) + ", more than " +
               std::to_string(MODEL_AGREEMENT) + " (one 8-bit level)");
    return found;
}

} // namespace IrisSlide
