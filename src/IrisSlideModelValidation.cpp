// Copyright (c) 2026 Aptix Bio
//
/**
 * @file IrisSlideModelValidation.cpp
 * @brief A trained model run through ONNX Runtime before the encoder embeds it (ModelValidation_32.12).
 *
 * RTM Encode_24
 *
 * The Iris Slide Encoder is licensed under the MIT software license.
 */
#include "IrisSlideModelValidation.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>
#include <vector>

#include "IrisSlideModel.hpp"
#include "IrisSlideOnnx.hpp"

namespace IrisSlide {
namespace {
constexpr std::size_t SAMPLES_RUN = 4;
} // namespace

ModelValidation validate_model (const TrainedModel& model, std::span<const ModelSample> samples,
                                std::span<const std::vector<float>> inferred, std::uint32_t tile_length)
{
    const OnnxModel ort(model.onnx, tile_length, OnnxDevice::CPU);
    ModelValidation found;
    if (!inferred.empty() && inferred.size() != samples.size())
        throw std::invalid_argument("the model's own inference of " + std::to_string(inferred.size()) + " samples for " +
                                    std::to_string(samples.size()));
    std::vector<float> ran(Model::tile_bytes(tile_length));
    for (std::size_t at = 0; at < std::min(samples.size(), SAMPLES_RUN); ++at) {
        ort.run(samples[at].decoded, ran);
        if (!inferred.empty()) {
            const std::vector<float>& own = inferred[at];
            for (std::size_t value = 0; value < ran.size(); ++value)
                found.largest_difference = std::max(found.largest_difference, std::abs(ran[value] - own[value]));
        }
        ++found.samples;
    }
    if (found.largest_difference > ONNX_RUNTIME_AGREEMENT)
        throw std::runtime_error("the slide's model does not run in ONNX Runtime: its corrections differ from its own inference by up to " +
                                 std::to_string(found.largest_difference) + ", more than " + std::to_string(ONNX_RUNTIME_AGREEMENT) +
                                 " (ONNX_RUNTIME_AGREEMENT, in 8-bit levels " + std::to_string(ONNX_RUNTIME_AGREEMENT / MODEL_AGREEMENT) + ")");
    return found;
}

} // namespace IrisSlide
