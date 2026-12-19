// Copyright (c) 2026 Aptix Bio
//
/**
 * @file IrisSlideModelValidation.hpp
 * @brief A trained model run through ONNX Runtime before the encoder embeds it (ModelValidation_32.12).
 *
 * RTM Encode_24
 *
 * ARCHITECTURE D39 (decided 2026-12-02): when a caller
 * asks (EncoderCipher::validate) in a build configured with IRIS_SLIDE_ONNX_RUNTIME=ON, the model a
 * trainer hands back, the reference model's or the caller's, is loaded by ONNX Runtime and run on
 * the samples the codebook is fitted to before the encoder fits it and embeds the model, so a slide never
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
/// The bar validation holds ONNX Runtime's CPU run of a model to: MODEL_AGREEMENT, and two 8-bit levels
/// on Linux arm64, where ONNX Runtime 1.32.0's build computes an fp16 Conv natively in fp16 (decided
/// 2026-12-06). Measured 2026-12-06 on one model and four tiles of the JPEG cipher golden: up to
/// 0.0022 from its macOS arm64 build on the same CPU at every graph optimization level, and up to
/// 0.0069 (1.75 levels) from the model's own inference on CI's arm64 runner; within 0.0001 on macOS
/// arm64 and Linux x64. A reader on Linux arm64 draws within the same two levels.
#if defined(__linux__) && defined(__aarch64__)
constexpr float ONNX_RUNTIME_AGREEMENT = 2.0F * MODEL_AGREEMENT;
#else
constexpr float ONNX_RUNTIME_AGREEMENT = MODEL_AGREEMENT;
#endif

/// What the check found: the samples run, and the largest difference from the model's inference.
struct ModelValidation {
    std::uint32_t samples = 0;
    float         largest_difference = 0.F;   ///< 0 when the model came with no inference
};

/// Loads @p model's ONNX in ONNX Runtime and checks it against the contract it is embedded under
/// (MODEL_CONTRACT_RGB_CORRECTIONS): one input `tiles` and one output `corrections`, each a rank-4
/// fp16 tensor of 48 channels whose other dimensions are named or fit @p tile_length; then runs it on
/// up to 4 of @p samples, each as [1, 48, tile_length / 4, tile_length / 4], and requires every
/// correction finite and, given the model's own inference of each sample (@p inferred, in order; none
/// when the model came with no inference), within ONNX_RUNTIME_AGREEMENT of it. Throws
/// std::runtime_error naming what failed.
ModelValidation validate_model (const TrainedModel& model, std::span<const ModelSample> samples,
                                std::span<const std::vector<float>> inferred, std::uint32_t tile_length);


} // namespace IrisSlide
#endif /* IrisSlideModelValidation_hpp */
