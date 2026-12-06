/**
 * @file IrisSlideModelValidation.hpp
 * @brief A trained model run through ONNX Runtime before the encoder embeds it (ModelValidation_32.12).
 *
 * RTM Encode_24
 *
 * ARCHITECTURE D39 (decided 2026-12-02): when a caller
 * asks (EncoderCipher::validate) in a build configured with IRIS_SLIDE_VALIDATION=ON, the model a
 * trainer hands back, the reference model's or the caller's, is loaded by ONNX Runtime and run on
 * the held-out samples before the encoder fits the codebook to it and embeds it, so a slide never
 * carries a model a reader cannot run. ONNX Runtime, a widely deployed runtime, is the check's
 * reference, at the version ports/onnxruntime pins, so the check is the same on every build.
 * Compiled only into such a build.
 *
 * The Iris Slide Encoder is licensed under the MIT software license.
 */
#ifndef IrisSlideModelValidation_hpp
#define IrisSlideModelValidation_hpp
#include <cstdint>
#include <span>

#include "IrisSlideEncoderCipher.hpp"

namespace IrisSlide {

/// How far ONNX Runtime's corrections may lie from the model's own inference (`correct`), in 0..1:
/// the graph runs in fp16 (its inputs, weights and sums), the inference as its trainer computes it,
/// so they differ by fp16's rounding. 1/255, one 8-bit level: the bar ARCHITECTURE D41 keeps for any
/// runtime that draws a slide beside the integer result.
constexpr float MODEL_AGREEMENT = 1.0F / 255.0F;

/// What the check found: the samples run, and the largest difference from the model's inference.
struct ModelValidation {
    std::uint32_t samples = 0;
    float         largest_difference = 0.F;   ///< 0 when the model came with no inference
};

/// Loads @p model's ONNX in ONNX Runtime and checks it against the contract it is embedded under
/// (MODEL_CONTRACT_RGB_CORRECTIONS): one input `tiles` and one output `corrections`, each a rank-4
/// fp16 tensor of 48 channels whose other dimensions are named or fit @p tile_length; then runs it on
/// up to 4 of @p samples, each as [1, 48, tile_length / 4, tile_length / 4], and requires every
/// correction finite and, when the model has its inference, within MODEL_AGREEMENT of it. Throws
/// std::runtime_error naming what failed.
ModelValidation validate_model (const TrainedModel& model, std::span<const ModelSample> samples, std::uint32_t tile_length);

/// The corrections the model @p onnx (a serialized ModelProto under MODEL_CONTRACT_RGB_CORRECTIONS)
/// gives the tile @p decoded (RGB8 in row order, @p tile_length a side) in ONNX Runtime, into @p
/// corrections (RGB in row order, in 0..1): a slide's own model run as a reader runs it, which the
/// round-trip tests score against the lossless source. Throws std::runtime_error naming what failed.
void onnx_corrections (std::span<const std::uint8_t> onnx, std::span<const std::uint8_t> decoded, std::uint32_t tile_length, std::span<float> corrections);

} // namespace IrisSlide
#endif /* IrisSlideModelValidation_hpp */
