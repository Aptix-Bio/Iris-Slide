// Copyright (c) 2026 Aptix Bio
//
/**
 * @file IrisSlideEncoderFit.cpp
 * @brief What the encoder does for a slide's cipher (TrainingSamples_32.4, CodebookFit_32.9): the checks on the
 * caller's EncoderCipher, the tissue score that chooses the samples, the reference model's trainer and the inference
 * it hands back, the codebook's fit to the model's residual, and each finest tile's indices, picked, coded and scored.
 * IrisSlideEncoder.cpp calls these in that order; IrisSlideEncoderFit.hpp says what each takes and gives.
 *
 * RTM Encode_21, Encode_22, Encode_23
 *
 * The Iris Slide Encoder is licensed under the MIT software license.
 */
#include "IrisSlidePriv.hpp"
#include "IrisSlideEncoderFit.hpp"
#include "IrisSIMDTensor.hpp"
#include "IrisSlideDeviceHooks.hpp"
#include "IrisSlideEncoderOptions.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>

#include "IrisSlideFidelity.hpp"
#include "IrisSlideModel.hpp"
#if IRIS_SLIDE_ONNX_RUNTIME
#include "IrisSlideOnnx.hpp"
#endif

namespace IrisSlide {
namespace {
using Model::CELL_SIDE;
using Model::EIGHT_BIT;
/// A pixel's luminance (ITU-R BT.601's luma weights, in thousandths, so the sum stays in integers).
std::uint32_t luminance_of (const std::uint8_t* rgb) noexcept
{
    constexpr std::uint32_t RED = 299U, GREEN = 587U, BLUE = 114U, THOUSANDTHS = 1000U;
    return (RED * rgb[0] + GREEN * rgb[1] + BLUE * rgb[2]) / THOUSANDTHS;
}
/// A pixel at least this bright (luminance, 0 to 255) whose channels spread less than GLASS_SPREAD is bare glass,
/// which a tissue score skips.
constexpr std::uint32_t GLASS_LUMINANCE = 220;
constexpr std::uint32_t GLASS_SPREAD    = 20;
bool is_glass (const std::uint8_t* rgb) noexcept
{
    const std::uint8_t high = std::max({rgb[0], rgb[1], rgb[2]}), low = std::min({rgb[0], rgb[1], rgb[2]});
    return luminance_of(rgb) >= GLASS_LUMINANCE && static_cast<std::uint32_t>(high - low) < GLASS_SPREAD;
}

/// The residual of each cell of a tile into @p residuals, cells row-major, a cell's 48 values its pixels in row order,
/// RGB together: the source less the decoded value corrected by @p corrections, clamped to 0..255. The tile's values
/// are walked in their own order, row-major RGB8, and each is written to its place in its cell.
void cell_residuals (std::span<const std::uint8_t> decoded, std::span<const std::uint8_t> source, std::span<const float> corrections,
                     std::uint32_t tile_length, float* residuals) noexcept
{
    const std::size_t cells_across = Model::cells_across(tile_length);
    for (std::size_t value_index = 0; value_index < std::size_t{tile_length} * tile_length * Model::CHANNELS; ++value_index) {
        const std::size_t pixel = value_index / Model::CHANNELS, pixel_column = pixel % tile_length, pixel_row = pixel / tile_length;
        const std::size_t cell = (pixel_row / CELL_SIDE) * cells_across + pixel_column / CELL_SIDE;
        const std::size_t value_in_cell = ((pixel_row % CELL_SIDE) * CELL_SIDE + pixel_column % CELL_SIDE) * Model::CHANNELS + value_index % Model::CHANNELS;
        const float corrected = std::clamp(static_cast<float>(decoded[value_index]) + EIGHT_BIT * corrections[value_index], 0.0F, EIGHT_BIT);
        residuals[cell * Codebook::VALUES + value_in_cell] = static_cast<float>(source[value_index]) - corrected;
    }
}

/// Each value's tissue weight (Model::tissue_weight times TISSUE_WEIGHT_SCALE, its pixel's opacity), in cell_residuals'
/// order, from @p source (TissueWeighted_47.7).
void cell_weights (std::span<const std::uint8_t> source, std::uint32_t tile_length, float* weights) noexcept
{
    const std::size_t cells_across = Model::cells_across(tile_length);
    for (std::size_t pixel = 0; pixel < std::size_t{tile_length} * tile_length; ++pixel) {
        const std::size_t pixel_column = pixel % tile_length, pixel_row = pixel / tile_length;
        const std::size_t cell = (pixel_row / CELL_SIDE) * cells_across + pixel_column / CELL_SIDE;
        const std::size_t first_in_cell = ((pixel_row % CELL_SIDE) * CELL_SIDE + pixel_column % CELL_SIDE) * Model::CHANNELS;
        const std::uint8_t* rgb = &source[pixel * Model::CHANNELS];
        const float weight = static_cast<float>(Model::tissue_weight(rgb[0], rgb[1], rgb[2])) * Model::TISSUE_WEIGHT_SCALE;
        for (std::size_t channel = 0; channel < Model::CHANNELS; ++channel) weights[cell * Codebook::VALUES + first_in_cell + channel] = weight;
    }
}

/// The finest tiles a CPU run of the model takes, [N, 48, cells, cells] (OrtBatched_45.18): eight, from whole-slide encodes on
/// an M5 Pro (2026-12-11): 1, 4, 8 and 16 took the same time before the Iris::SIMD kernels; after them a batch of one took
/// slides of 11,817 and 17,628 finest tiles from 14.0 to 18.7 s and from 24.9 to 31.4 s, the encode's workers then handing
/// ONNX Runtime eight times the runs. A device's inference names its own batch through the hook (DeviceHooks_45.4).
constexpr std::uint32_t ONNX_BATCH_TILES = 8;

// RTM Encode_29 (OrtInference_45.14, DeviceInference_45.27): the model's inference is its run on the contract's tensors,
// through the parent build's device hook where it is built, else ONNX Runtime's run of the slide's own graph on its CPU
// provider, one thread a run, so the encoder's workers run batches side by side, the corrections the codebook is fitted
// to those a reader's ONNX Runtime computes (D39, D46). The uint8 graph's run in ONNX Runtime is ONNX's integer
// arithmetic, exact, so its corrections are the same bits on every machine (D40, D41); a device's are held to
// MODEL_AGREEMENT. A build with neither has no inference here, and check_cipher refuses the reference model in it.
TrainedModel onnx_model_of (std::span<const std::uint8_t> onnx, std::uint32_t tile_length, ModelRan* ran, CodeWith* pick)
{
    TrainedModel model;
    model.onnx.assign(onnx.begin(), onnx.end());
#if IRIS_CORE_DEVICE_ACTIVE
    // The device's run where it makes the model; ONNX Runtime's where it refuses it or fails (no tier refuses to
    // encode), the reason kept for the log.
    try {
        device_hooks::DeviceModel device;
        const Result made = device_hooks::model_inference(std::span(model.onnx), tile_length, device);
        if (made.failed()) throw std::runtime_error(made.message);
        if (!device.correct) throw std::runtime_error("the device hook made the slide's model with no run");
        model.batch_tiles = device.batch_tiles;
        model.correct = std::move(device.correct);
        if (ran) {
            ran->device_inference = true;
            if (pick) *pick = std::move(device.code_with);
        }
        return model;
    } catch (const std::exception& refused) {
#if IRIS_SLIDE_ONNX_RUNTIME
        if (ran) ran->fallback += std::string(ran->fallback.empty() ? "" : "; ") + "inference on ONNX Runtime: " + refused.what();
#else
        throw;
#endif
    }
#endif
#if IRIS_SLIDE_ONNX_RUNTIME
    // RTM Encode_44 (D49 amended 2026-12-18): on the GPU of a plugin beside ONNX Runtime where one lies there, its CPU
    // otherwise; the log names the provider, and why a GPU was passed over.
    const auto session = std::make_shared<const OnnxModel>(std::span(model.onnx), tile_length, OnnxDevice::CHOSEN_BY_RUNTIME);
    if (ran) {
        ran->inference_provider = session->provider();
        const OnnxProvider preferred = preferred_onnx_provider();
        if (!preferred.passed_over.empty())
            ran->fallback += std::string(ran->fallback.empty() ? "" : "; ") + "inference on a GPU: " + preferred.passed_over;
        else if (!preferred.refused.empty())   // a GPU taken, beside a plugin ONNX Runtime did not register
            ran->fallback += std::string(ran->fallback.empty() ? "" : "; ") + "plugins not registered: " + preferred.refused;
    }
    model.batch_tiles = ONNX_BATCH_TILES;   // RTM Encode_29 (OrtBatched_45.18): [N, 48, cells, cells] a run
    model.correct = tensor_inference(
        [session](const TensorBatch& batch, const InferenceDone& on_inferred) noexcept -> Result {
            try {
                session->run_tensor(batch.tiles, batch.input, batch.corrections);
            } catch (const std::exception& failed) {
                return codec_failure(SlideError::ENCODER_FAILED, failed.what());   // refused: no completion
            }
            on_inferred(Result::success());
            return Result::success();
        },
        tile_length);
#else
    (void)tile_length;
#endif
    return model;
}
} // namespace

// RTM Encode_29 (DeviceInference_45.27): a batch's tiles packed into the contract's input once, here, by Iris::SIMD's
// kernels, whatever runs the model, and its corrections unpacked from the contract's output the same way.
ModelInference tensor_inference (TensorInference run, std::uint32_t tile_length)
{
    // A call's tensors, kept until its run completes, which may be after the call returns. A refusal, the batch's or the
    // run's, is returned and calls no completion; the run calls its completion once (TensorInference), so the
    // encoder's completion is called once (DeviceHooksResult_45.39).
    struct Pending {
        std::vector<std::uint16_t> input, output;
        std::span<float>           corrections;
        InferenceDone              on_inferred;
    };
    return [run = std::move(run), tile_length](const InferenceBatch& batch, const InferenceDone& on_inferred) noexcept -> Result {
        const std::size_t values = std::size_t{batch.tiles} * Model::tile_bytes(tile_length);
        if (batch.tile_length != tile_length || batch.tiles == 0 || batch.decoded.size() != values || batch.corrections.size() != values)
            return codec_failure(SlideError::ENCODER_FAILED, "a batch of " + std::to_string(batch.tiles) + " tiles of " +
                                                             std::to_string(batch.tile_length) + " pixels, " + std::to_string(batch.decoded.size()) +
                                                             " values into " + std::to_string(batch.corrections.size()) +
                                                             ", for a model run on tiles of " + std::to_string(tile_length));
        std::shared_ptr<Pending> pending;
        try {
            pending = std::make_shared<Pending>();
            pending->input.resize(values);
            pending->output.resize(values);
            pending->corrections = batch.corrections;
            pending->on_inferred = on_inferred;
            Model::to_contract(batch.decoded, tile_length, pending->input);
        } catch (const std::exception& refused) {
            return codec_failure(SlideError::ENCODER_FAILED, refused.what());
        }
        const InferenceDone on_finished = [pending, tile_length](Result result) {
            if (result.succeeded()) {
                const bool is_finite = Model::from_contract(pending->output, tile_length, pending->corrections);
                if (!is_finite) result = codec_failure(SlideError::ENCODER_FAILED, "the slide's model gave a correction that is not finite");
            }
            pending->on_inferred(std::move(result));
        };
        return run({.tiles = batch.tiles, .tile_length = tile_length, .input = pending->input, .corrections = pending->output}, on_finished);
    };
}

TrainedModel model_of (const Model::Weights& weights, std::uint32_t tile_length, ModelRan* ran, CodeWith* pick)
{
    const auto model_bytes = Model::onnx_model(Model::fold(weights));
    return onnx_model_of(model_bytes, tile_length, ran, pick);
}

namespace {
/// The tile drawn_tile draws, a row at a time through Iris::SIMD's kernel (TensorSimd_45.21): into @p drawn when it is not
/// null, scored against @p source when it is not null; the squared error. A row's codebook entries are gathered once,
/// each cell's 12 values of the row's place in it, so the kernel reads them as it reads the values.
std::uint64_t draw_rows (std::span<const std::uint8_t> decoded, std::span<const float> corrections, const Codebook::Fitted* codebook,
                         std::span<const std::uint16_t> indices, std::uint32_t tile_length, const std::uint8_t* source, std::uint8_t* drawn)
{
    const std::size_t cells_across = Model::cells_across(tile_length), tile_values = Model::tile_bytes(tile_length);
    if (decoded.size() != tile_values || corrections.size() != tile_values || (codebook && indices.size() != Model::cells_of(tile_length)))
        throw std::invalid_argument("a drawn tile of length " + std::to_string(tile_length) + " from " + std::to_string(decoded.size()) +
                                    " values, " + std::to_string(corrections.size()) + " corrections and " +
                                    std::to_string(indices.size()) + " indices");
    const std::size_t row_values = std::size_t{tile_length} * Model::CHANNELS, cell_row_values = CELL_SIDE * Model::CHANNELS;
    std::vector<double> row_entries(codebook ? row_values : 0);
    std::uint64_t squared_error = 0;
    for (std::size_t pixel_row = 0; pixel_row < tile_length; ++pixel_row) {
        if (codebook)
            for (std::size_t cell = 0; cell < cells_across; ++cell) {
                const std::size_t entry = indices[(pixel_row / CELL_SIDE) * cells_across + cell];
                const double* entry_row = &codebook->applied[entry * Codebook::VALUES + (pixel_row % CELL_SIDE) * cell_row_values];
                std::copy(entry_row, entry_row + cell_row_values, row_entries.begin() + static_cast<std::ptrdiff_t>(cell * cell_row_values));
            }
        const std::size_t row_start = pixel_row * row_values;
        squared_error += Iris::SIMD::drawn_values(decoded.data() + row_start, corrections.data() + row_start,
                                                  codebook ? row_entries.data() : nullptr, source ? source + row_start : nullptr,
                                                  drawn ? drawn + row_start : nullptr, row_values);
    }
    return squared_error;
}
} // namespace

std::vector<std::uint8_t> drawn_tile (std::span<const std::uint8_t> decoded, std::span<const float> corrections,
                                      const Codebook::Fitted* codebook, std::span<const std::uint16_t> indices,
                                      std::uint32_t tile_length)
{
    std::vector<std::uint8_t> drawn(Model::tile_bytes(tile_length));
    draw_rows(decoded, corrections, codebook, indices, tile_length, nullptr, drawn.data());
    return drawn;
}

Fidelity::Score drawn_score (std::span<const std::uint8_t> decoded, std::span<const float> corrections, const Codebook::Fitted* codebook,
                             std::span<const std::uint16_t> indices, std::span<const std::uint8_t> source, std::uint32_t tile_length)
{
    if (source.size() != Model::tile_bytes(tile_length))
        throw std::invalid_argument("a drawn tile scored against a source of " + std::to_string(source.size()) + " bytes; " +
                                    std::to_string(Model::tile_bytes(tile_length)) + " for a tile of " + std::to_string(tile_length) + " pixels");
    const std::uint64_t squared = draw_rows(decoded, corrections, codebook, indices, tile_length, source.data(), nullptr);
    return {.squared_error = static_cast<double>(squared), .values = source.size()};
}

void check_cipher (const EncoderCipher& cipher)
{
    if (static_cast<std::uint8_t>(cipher.model) > static_cast<std::uint8_t>(EncoderModel::MODEL_CALLER))
        throw std::runtime_error("model " + std::to_string(static_cast<int>(cipher.model)) + " is not one EncoderModel names");
    switch (cipher.model) {
        case EncoderModel::MODEL_NONE:
        case EncoderModel::MODEL_REFERENCE:
            if (cipher.trainer) throw std::runtime_error("a trainer was given with a model other than MODEL_CALLER; it would not be called");
            break;
        case EncoderModel::MODEL_CALLER:
            if (!cipher.trainer) throw std::runtime_error("MODEL_CALLER was asked for with no trainer");
            break;
    }
    if (cipher.precision && static_cast<std::uint8_t>(*cipher.precision) > static_cast<std::uint8_t>(ModelPrecision::MODEL_UINT8))
        throw std::runtime_error("precision " + std::to_string(static_cast<int>(*cipher.precision)) + " is not one ModelPrecision names");
    // RTM Encode_20: a precision is the reference model's; one set with a caller's model, which brings its own, or
    // with none would be ignored, so it is refused naming it.
    if (cipher.precision && cipher.model != EncoderModel::MODEL_REFERENCE)
        throw std::runtime_error("precision " + std::string(precision_name(*cipher.precision)) + " was asked for with a model other than "
                                 "MODEL_REFERENCE; a caller's model brings its own precision");
    if (cipher.model == EncoderModel::MODEL_NONE) return;
    if (cipher.codebook_entries == 1 || cipher.codebook_entries > RANS_SYMBOLS_MAX)
        throw std::runtime_error("a codebook of " + std::to_string(cipher.codebook_entries) + " entries; 0 for none, or " +
                                 std::to_string(RANS_SYMBOLS_MIN) + " to " + std::to_string(RANS_SYMBOLS_MAX));
    if (!std::isfinite(cipher.codebook_lambda) || cipher.codebook_lambda < 0.F)
        throw std::runtime_error("a codebook lambda of " + std::to_string(cipher.codebook_lambda) + "; finite and at least 0");
    if (cipher.samples == 0) throw std::runtime_error("0 samples to train the slide's model on");
    // RTM Encode_29 (OrtInference_45.14, DeviceHooks_45.4): the reference model infers through ONNX Runtime in the
    // open build, or through the parent build's device hook.
    if (cipher.model == EncoderModel::MODEL_REFERENCE && !is_validation_built() && !is_device_hooks_built())
        throw std::runtime_error("the reference model's cipher was asked for in a build with neither ONNX Runtime nor the device "
                                 "hooks, one of which runs its inference; configure with IRIS_SLIDE_ONNX_RUNTIME=ON");
    if (cipher.validate && !is_validation_built())
        throw std::runtime_error("validate was asked for in a build without ONNX Runtime; configure with IRIS_SLIDE_ONNX_RUNTIME=ON");
    // RTM Encode_25 (ScoreOnce_45.5): the log's SSIM is computed by ONNX Runtime.
    if (cipher.log_ssim && !is_validation_built())
        throw std::runtime_error("log_ssim was asked for in a build without ONNX Runtime, which computes it; configure with IRIS_SLIDE_ONNX_RUNTIME=ON");
}

bool is_validation_built () noexcept
{
#if IRIS_SLIDE_ONNX_RUNTIME
    return true;
#else
    return false;
#endif
}

double tissue_score (std::span<const std::uint8_t> rgba, std::uint32_t length) noexcept
{
    const auto luminance = [rgba](std::size_t pixel) { return luminance_of(&rgba[pixel * RGBA_BYTES]); };
    // Each pixel that is not glass adds its luminance steps to its right and lower neighbors; the last row and column
    // have no such neighbors and add nothing.
    std::uint64_t luminance_steps = 0;
    for (std::uint32_t pixel_row = 0; pixel_row + 1 < length; ++pixel_row)
        for (std::uint32_t pixel_column = 0; pixel_column + 1 < length; ++pixel_column) {
            const std::size_t pixel = std::size_t{pixel_row} * length + pixel_column;
            if (is_glass(&rgba[pixel * RGBA_BYTES])) continue;
            const auto here = static_cast<std::int64_t>(luminance(pixel));
            luminance_steps += static_cast<std::uint64_t>(std::abs(here - static_cast<std::int64_t>(luminance(pixel + 1))) +
                                                          std::abs(here - static_cast<std::int64_t>(luminance(pixel + length))));
        }
    return static_cast<double>(luminance_steps) / (static_cast<double>(length) * length);
}

std::vector<std::uint8_t> rgb_of (std::span<const std::uint8_t> rgba)
{
    std::vector<std::uint8_t> rgb(rgba.size() / RGBA_BYTES * Model::CHANNELS);
    for (std::size_t pixel = 0; pixel < rgba.size() / RGBA_BYTES; ++pixel)
        for (std::size_t channel = 0; channel < Model::CHANNELS; ++channel) rgb[pixel * Model::CHANNELS + channel] = rgba[pixel * RGBA_BYTES + channel];
    return rgb;
}

TrainedModel model_of (const Model::QuantizedGraph& graph, std::uint32_t tile_length, ModelRan* ran, CodeWith* pick)
{
    const auto model_bytes = Model::onnx_model(graph);
    return onnx_model_of(model_bytes, tile_length, ran, pick);
}

namespace {
/// The model a slide carries from the reference model's trained weights, quantized as they ship: for MODEL_UINT8 the
/// folded graph quantized (D41), its scales set on the training samples as a viewer decodes them, else the fp16 graph;
/// how both the CPU's and a device's training end (DeviceTrainer_45.28).
ReferenceModel reference_model_of (const Model::Weights& weights, ModelPrecision precision, std::span<const ModelSample> train,
                                   std::uint32_t tile_length, std::uint32_t concurrency, ModelRan* ran)
{
    ReferenceModel made;
    if (precision != ModelPrecision::MODEL_UINT8) {
        made.model = model_of(weights, tile_length, ran, &made.code_with);
        return made;
    }
    std::vector<std::span<const std::uint8_t>> calibration;
    for (const ModelSample& sample : train) calibration.push_back(sample.decoded);
    made.model = model_of(Model::quantize(Model::fold(weights), calibration, tile_length, std::max(1U, concurrency)), tile_length, ran,
                          &made.code_with);
    return made;
}

std::vector<Model::TrainingTile> training_tiles (std::span<const ModelSample> samples)
{
    std::vector<Model::TrainingTile> tiles;
    for (const ModelSample& sample : samples) tiles.push_back({.decoded = sample.decoded, .source = sample.source});
    return tiles;
}

/// The reference model trained on the CPU (`concurrency` threads) and completed with its model.
void train_on_cpu (const ModelTrainingInfo& info, ModelPrecision precision, const ReferenceTrained& trained, ModelRan* ran)
{
    ReferenceModel model;
    try {
        const auto train = training_tiles(info.train);
        const Model::TrainResult result = Model::train({.train = train, .tile_length = info.tile_length,
                                                            .threads = std::max(1U, info.concurrency)});
        model = reference_model_of(result.weights, precision, info.train.first(std::min<std::size_t>(info.train.size(), CODEBOOK_FIT_SAMPLES)),
                                   info.tile_length, info.concurrency, ran);
    } catch (const std::exception& error) {
        trained(codec_failure(SlideError::ENCODER_FAILED, std::string("the reference model did not train: ") + error.what()), {});
        return;
    }
    trained(Result::success(), std::move(model));
}

#if IRIS_CORE_DEVICE_ACTIVE
/// What the device trainer's completion reads, kept until it is called: the samples, the plan and the training tiles.
struct DeviceTraining {
    ModelTrainingInfo                info;
    std::vector<ModelSample>         train;
    std::vector<Model::TrainingTile> train_tiles;
    Model::TrainDesc                 desc;
    Model::TrainingPlan              schedule;
    std::vector<std::uint8_t>        decoded, source;   // the training tiles back to back, RGB8
};

/// RTM Encode_29: the device trainer's completion: a failure hands the samples to the CPU (@p on_cpu, the reason kept for
/// the log); trained @p weights end as the CPU trainer's do, and the reference model completes.
void finish_device_training (const DeviceTraining& kept, ModelPrecision precision, const ReferenceTrained& trained, ModelRan* ran,
                             const std::function<void(const std::string&)>& on_cpu, const Result& result, const Model::Weights& weights)
{
    if (result.failed()) {
        on_cpu(result.message);
        return;
    }
    ReferenceModel model;
    try {
        const Model::TrainResult ended = Model::finished(kept.desc, weights);
        const std::span<const ModelSample> fit = std::span<const ModelSample>(kept.train).first(std::min<std::size_t>(kept.train.size(), CODEBOOK_FIT_SAMPLES));
        model = reference_model_of(ended.weights, precision, fit, kept.desc.tile_length, kept.info.concurrency, ran);
    } catch (const std::exception& error) {
        trained(codec_failure(SlideError::ENCODER_FAILED, std::string("the device's model did not end: ") + error.what()), {});
        return;
    }
    if (ran) ran->device_trained = true;
    trained(Result::success(), std::move(model));
}
#endif
} // namespace

ReferenceTrainer reference_trainer (ModelPrecision precision, std::shared_ptr<ModelRan> ran)
{
#if IRIS_CORE_DEVICE_ACTIVE
    // RTM Encode_29 (DeviceTrainer_45.28): the parent build's device trains to the CPU trainer's own schedule, on the
    // samples' RGB8 as they are (no float tensors: TissueWeighted_47.7), DEVICE_TILES_PER_STEP tiles a step; the weights it
    // hands back end as the CPU's do. Where the device
    // fails, the CPU trains instead (no tier refuses to encode), the reason kept for the log. What the device's
    // completion reads is kept until it is called.
    return [precision, ran](const ModelTrainingInfo& info, ReferenceTrained trained) {
        const auto kept = std::make_shared<DeviceTraining>();
        const auto on_cpu = [kept, precision, trained, ran](const std::string& why) {
            if (ran) ran->fallback += std::string(ran->fallback.empty() ? "" : "; ") + "training on the CPU: " + why;
            train_on_cpu(kept->info, precision, trained, ran.get());
        };
        try {
            kept->train.assign(info.train.begin(), info.train.end());
            kept->info = info;
            kept->info.train = kept->train;
            kept->train_tiles = training_tiles(kept->train);
            kept->desc = {.train = kept->train_tiles, .tile_length = info.tile_length};
            kept->desc.recipe.tiles = DEVICE_TILES_PER_STEP;
            kept->schedule = Model::training_schedule(kept->desc);
            for (const ModelSample& sample : kept->train) {
                kept->decoded.insert(kept->decoded.end(), sample.decoded.begin(), sample.decoded.end());
                kept->source.insert(kept->source.end(), sample.source.begin(), sample.source.end());
            }
            const Result handed = device_hooks::train_model(
                kept->desc.recipe, info.tile_length, kept->decoded, kept->source, kept->schedule,
                [kept, precision, trained, ran, on_cpu](Result result, const Model::Weights& weights) {
                    finish_device_training(*kept, precision, trained, ran.get(), on_cpu, result, weights);
                });
            if (handed.failed()) on_cpu(handed.message);   // refused: its completion will not be called
        } catch (const std::exception& error) {
            on_cpu(error.what());
        }
    };
#else
    return [precision, ran](const ModelTrainingInfo& info, ReferenceTrained trained) { train_on_cpu(info, precision, trained, ran.get()); };
#endif
}


CipherCodebook fit_cipher_codebook (std::span<const ModelSample> train, std::span<const std::vector<float>> corrections,
                                    std::uint32_t tile_length, std::uint32_t entries, double lambda, std::uint32_t threads)
{
    if (corrections.size() != train.size())
        throw std::invalid_argument(std::to_string(corrections.size()) + " tiles' corrections for " + std::to_string(train.size()) + " samples");
    const std::size_t cells = Model::cells_of(tile_length);
    std::vector<float> residuals(train.size() * cells * Codebook::VALUES);
    for (std::size_t sample = 0; sample < train.size(); ++sample)
        cell_residuals(train[sample].decoded, train[sample].source, corrections[sample], tile_length, &residuals[sample * cells * Codebook::VALUES]);
    std::vector<float> weights(residuals.size());   // TissueWeighted_47.7: the fit weighs each value by its pixel's opacity
    for (std::size_t sample = 0; sample < train.size(); ++sample)
        cell_weights(train[sample].source, tile_length, &weights[sample * cells * Codebook::VALUES]);
    Codebook::Fitted fitted = Codebook::fit(residuals, entries, lambda, Codebook::SEED, threads, weights);
    RansTable table(fitted.precision, fitted.frequencies);
    return {.fitted = std::move(fitted), .table = std::move(table)};
}

CodedTile code_tile (const CipherCodebook& codebook, std::span<const float> corrections, std::span<const std::uint8_t> decoded,
                     std::span<const std::uint8_t> source, std::uint32_t tile_length, double lambda, std::uint8_t lanes)
{
    // 1. Each cell's residual, and the entry chosen for it; a tile whose cells all take entry 0 carries no stream.
    const std::size_t cells = Model::cells_of(tile_length);
    std::vector<float> residuals(cells * Codebook::VALUES);
    cell_residuals(decoded, source, corrections, tile_length, residuals.data());
    std::vector<float> weights(residuals.size());   // TissueWeighted_47.7, as the fit
    cell_weights(source, tile_length, weights.data());
    std::vector<std::uint16_t> indices(cells);
    Codebook::choose(codebook.fitted, residuals, lambda, indices, weights);
    return code_indices(codebook, std::move(indices), lanes);
}

CodedTile code_indices (const CipherCodebook& codebook, std::vector<std::uint16_t> indices, std::uint8_t lanes)
{
    CodedTile coded;
    coded.indices = std::move(indices);
    const std::size_t cells = coded.indices.size();
    if (std::ranges::all_of(coded.indices, [](std::uint16_t index) { return index == 0; })) return coded;
    // 2. The indices coded into rANS lanes, in scratch sized for the worst case, a refill a cell.
    std::vector<std::uint8_t> scratch(rans_scratch_bytes(cells, lanes));
    coded.lanes.resize(lanes);
    encode_rans_lanes(codebook.table, coded.indices, scratch, coded.lanes);
    // 3. The lanes copied back to back into a buffer of their own size, each lane's span moved onto its copy, since
    //    the tile is kept until the slide is sealed; the scratch is released with this call.
    std::size_t lane_bytes = 0;
    for (const auto lane : coded.lanes) lane_bytes += lane.size();
    coded.bytes.resize(lane_bytes);
    std::size_t lane_offset = 0;
    for (auto& lane : coded.lanes) {
        std::ranges::copy(lane, coded.bytes.begin() + static_cast<std::ptrdiff_t>(lane_offset));
        lane = std::span<const std::uint8_t>(coded.bytes.data() + lane_offset, lane.size());
        lane_offset += lane.size();
    }
    return coded;
}

} // namespace IrisSlide
