/**
 * @file IrisSlideEncoderFit.cpp
 * @brief What the encoder does for a slide's cipher (TrainingSamples_32.4, CodebookFit_32.9).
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
constexpr std::uint32_t GLASS_LUMINANCE = 220;   ///< a pixel this bright and this grey is bare glass, which a tissue score skips
constexpr std::uint32_t GLASS_SPREAD    = 20;

/// The residual of each cell of a tile, cells row-major, a cell's 48 values its pixels in row order,
/// RGB together: the source less the decoded value corrected by @p corrections, clamped to 0..255.
void cell_residuals (std::span<const std::uint8_t> decoded, std::span<const std::uint8_t> source, std::span<const float> corrections,
                     std::uint32_t length, float* out) noexcept
{
    const std::size_t across = Model::cells_across(length);
    for (std::size_t at = 0; at < std::size_t{length} * length * Model::CHANNELS; ++at) {
        const std::size_t pixel = at / Model::CHANNELS, x = pixel % length, y = pixel / length;
        const std::size_t cell = (y / CELL_SIDE) * across + x / CELL_SIDE, value = ((y % CELL_SIDE) * CELL_SIDE + x % CELL_SIDE) * Model::CHANNELS + at % Model::CHANNELS;
        const float corrected = std::clamp(static_cast<float>(decoded[at]) + EIGHT_BIT * corrections[at], 0.0F, EIGHT_BIT);
        out[cell * Codebook::VALUES + value] = static_cast<float>(source[at]) - corrected;
    }
}

} // namespace

namespace {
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
TrainedModel onnx_model_of (std::span<const std::uint8_t> onnx, std::uint32_t tile_length)
{
    TrainedModel model;
    model.onnx.assign(onnx.begin(), onnx.end());
#if IRIS_SLIDE_DEVICE_HOOKS
    device_hooks::DeviceModel device = device_hooks::model_inference(std::span(model.onnx), tile_length);
    if (!device.run) throw std::runtime_error("the device hook made the slide's model with no run");
    model.batch_tiles = device.batch_tiles;
    model.correct = tensor_inference(std::move(device.run), tile_length);
#elif IRIS_SLIDE_ONNX_RUNTIME
    const auto session = std::make_shared<const OnnxModel>(std::span(model.onnx), tile_length, OnnxDevice::CPU);
    model.batch_tiles = ONNX_BATCH_TILES;   // RTM Encode_29 (OrtBatched_45.18): [N, 48, cells, cells] a run
    model.correct = tensor_inference(
        [session](const TensorBatch& batch, const InferenceDone& done) {
            session->run_tensor(batch.tiles, batch.input, batch.corrections);
            done(Result::success());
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
    // A call's tensors, kept until its run completes, which may be after the call returns; the flag lets the first of the
    // run's completion and its throw through, so the encoder's completion is called once.
    struct Pending {
        std::vector<std::uint16_t> input, output;
        std::span<float>           corrections;
        InferenceDone              done;
        std::atomic_flag           completed = ATOMIC_FLAG_INIT;
    };
    const auto complete = [](Pending& pending, Result result) {
        if (pending.completed.test_and_set()) return;
        pending.done(std::move(result));
    };
    return [run = std::move(run), tile_length, complete](const InferenceBatch& batch, const InferenceDone& done) {
        std::shared_ptr<Pending> pending;
        try {
            const std::size_t values = std::size_t{batch.tiles} * Model::tile_bytes(tile_length);
            if (batch.tile_length != tile_length || batch.tiles == 0 || batch.decoded.size() != values || batch.corrections.size() != values)
                throw std::invalid_argument("a batch of " + std::to_string(batch.tiles) + " tiles of " + std::to_string(batch.tile_length) +
                                            " pixels, " + std::to_string(batch.decoded.size()) + " values into " +
                                            std::to_string(batch.corrections.size()) + ", for a model run on tiles of " +
                                            std::to_string(tile_length));
            pending = std::make_shared<Pending>();
            pending->input.resize(values);
            pending->output.resize(values);
            pending->corrections = batch.corrections;
            pending->done = done;
            Model::to_contract(batch.decoded, tile_length, pending->input);
        } catch (const std::exception& refused) {
            done(codec_failure(SlideError::ENCODER_FAILED, refused.what()));
            return;
        }
        const InferenceDone finished = [pending, tile_length, complete](Result result) {
            if (result.succeeded() && !Model::from_contract(pending->output, tile_length, pending->corrections))
                result = codec_failure(SlideError::ENCODER_FAILED, "the slide's model gave a correction that is not finite");
            complete(*pending, std::move(result));
        };
        try {
            run({.tiles = batch.tiles, .tile_length = tile_length, .input = pending->input, .corrections = pending->output}, finished);
        } catch (const std::exception& failed) {
            complete(*pending, codec_failure(SlideError::ENCODER_FAILED, failed.what()));
        }
    };
}

TrainedModel model_of (const Model::Weights& weights, std::uint32_t tile_length)
{
    const auto model_bytes = Model::onnx_model(Model::fold(weights));
    return onnx_model_of(model_bytes, tile_length);
}

namespace {
/// The tile drawn_tile draws, a row at a time through Iris::SIMD's kernel (TensorSimd_45.21): into @p drawn when it is not
/// null, scored against @p source when it is not null; the squared error. A row's codebook entries are gathered once,
/// each cell's 12 values of the row's place in it, so the kernel reads them as it reads the values.
std::uint64_t draw_rows (std::span<const std::uint8_t> decoded, std::span<const float> corrections, const Codebook::Fitted* codebook,
                         std::span<const std::uint16_t> indices, std::uint32_t tile_length, const std::uint8_t* source, std::uint8_t* drawn)
{
    const std::size_t across = Model::cells_across(tile_length), bytes = Model::tile_bytes(tile_length);
    if (decoded.size() != bytes || corrections.size() != bytes || (codebook && indices.size() != Model::cells_of(tile_length)))
        throw std::invalid_argument("a drawn tile of length " + std::to_string(tile_length) + " from " + std::to_string(decoded.size()) +
                                    " values, " + std::to_string(corrections.size()) + " corrections and " +
                                    std::to_string(indices.size()) + " indices");
    const std::size_t row_values = std::size_t{tile_length} * Model::CHANNELS, cell_row = CELL_SIDE * Model::CHANNELS;
    std::vector<double> entries(codebook ? row_values : 0);
    std::uint64_t squared = 0;
    for (std::size_t y = 0; y < tile_length; ++y) {
        if (codebook)
            for (std::size_t cell = 0; cell < across; ++cell) {
                const double* place = &codebook->applied[std::size_t{indices[(y / CELL_SIDE) * across + cell]} * Codebook::VALUES + (y % CELL_SIDE) * cell_row];
                std::copy(place, place + cell_row, entries.begin() + static_cast<std::ptrdiff_t>(cell * cell_row));
            }
        const std::size_t at = y * row_values;
        squared += Iris::SIMD::drawn_values(decoded.data() + at, corrections.data() + at, codebook ? entries.data() : nullptr,
                                            source ? source + at : nullptr, drawn ? drawn + at : nullptr, row_values);
    }
    return squared;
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
    const auto luminance = [rgba](std::size_t pixel) {
        const std::uint8_t* p = &rgba[pixel * RGBA_BYTES];
        // ITU-R BT.601's luma weights, in thousandths, so the sum stays in integers
        constexpr std::uint32_t RED = 299U, GREEN = 587U, BLUE = 114U, THOUSANDTHS = 1000U;
        return (RED * p[0] + GREEN * p[1] + BLUE * p[2]) / THOUSANDTHS;
    };
    const auto is_glass = [rgba, luminance](std::size_t pixel) {
        const std::uint8_t* p = &rgba[pixel * RGBA_BYTES];
        const std::uint8_t high = std::max({p[0], p[1], p[2]}), low = std::min({p[0], p[1], p[2]});
        return luminance(pixel) >= GLASS_LUMINANCE && static_cast<std::uint32_t>(high - low) < GLASS_SPREAD;
    };
    std::uint64_t steps = 0;
    for (std::uint32_t y = 0; y + 1 < length; ++y)
        for (std::uint32_t x = 0; x + 1 < length; ++x) {
            const std::size_t at = std::size_t{y} * length + x;
            if (is_glass(at)) continue;
            const auto here = static_cast<std::int64_t>(luminance(at));
            steps += static_cast<std::uint64_t>(std::abs(here - static_cast<std::int64_t>(luminance(at + 1))) +
                                                std::abs(here - static_cast<std::int64_t>(luminance(at + length))));
        }
    return static_cast<double>(steps) / (static_cast<double>(length) * length);
}

std::vector<std::uint8_t> rgb_of (std::span<const std::uint8_t> rgba)
{
    std::vector<std::uint8_t> rgb(rgba.size() / RGBA_BYTES * Model::CHANNELS);
    for (std::size_t pixel = 0; pixel < rgba.size() / RGBA_BYTES; ++pixel)
        for (std::size_t ch = 0; ch < Model::CHANNELS; ++ch) rgb[pixel * Model::CHANNELS + ch] = rgba[pixel * RGBA_BYTES + ch];
    return rgb;
}

TrainedModel model_of (const Model::QuantizedGraph& graph, std::uint32_t tile_length)
{
    const auto model_bytes = Model::onnx_model(graph);
    return onnx_model_of(model_bytes, tile_length);
}

namespace {
/// The model a slide carries from the reference model's trained weights, quantized as they ship: for MODEL_UINT8 the
/// folded graph quantized (D41), its scales set on the training samples as a viewer decodes them, else the fp16 graph;
/// how both the CPU's and a device's training end (DeviceTrainer_45.28).
TrainedModel reference_model_of (const Model::Weights& weights, ModelPrecision precision, std::span<const ModelSample> train,
                                 std::uint32_t tile_length, std::uint32_t concurrency)
{
    if (precision != ModelPrecision::MODEL_UINT8) return model_of(weights, tile_length);
    std::vector<std::span<const std::uint8_t>> calibration;
    for (const ModelSample& s : train) calibration.push_back(s.decoded);
    return model_of(Model::quantize(Model::fold(weights), calibration, tile_length, std::max(1U, concurrency)), tile_length);
}

std::vector<Model::TrainingTile> training_tiles (std::span<const ModelSample> samples)
{
    std::vector<Model::TrainingTile> tiles;
    for (const ModelSample& s : samples) tiles.push_back({.decoded = s.decoded, .source = s.source});
    return tiles;
}
} // namespace

ModelTrainer reference_trainer (ModelPrecision precision)
{
#if IRIS_SLIDE_DEVICE_HOOKS
    // RTM Encode_29 (DeviceTrainer_45.28): the parent build's device trains to the CPU trainer's own plan; the weights it
    // hands back end as the CPU's do. What the device's completion reads is kept until it is called: the samples' bytes
    // last that long (ModelTrainingInfo), and the lists of them and the plan are copied here.
    return [precision](const ModelTrainingInfo& info, ModelTrained trained) {
        struct Kept {
            std::vector<ModelSample>         train, held_out;
            std::vector<Model::TrainingTile> train_tiles, held_tiles;
            Model::TrainDesc                 desc;
            Model::TrainingPlan              plan;
            std::uint32_t                    concurrency = 1;
        };
        const auto kept = std::make_shared<Kept>();
        try {
            kept->train.assign(info.train.begin(), info.train.end());
            kept->held_out.assign(info.held_out.begin(), info.held_out.end());
            kept->train_tiles = training_tiles(kept->train);
            kept->held_tiles = training_tiles(kept->held_out);
            kept->desc = {.train = kept->train_tiles, .held_out = kept->held_tiles, .tile_length = info.tile_length};
            kept->plan = Model::training_plan(kept->desc);
            kept->concurrency = info.concurrency;
            device_hooks::train_model(kept->desc.recipe, info.tile_length, kept->plan,
                                      [kept, precision, trained](Result result, const Model::Weights& weights) {
                                          if (result.failed()) {
                                              trained(std::move(result), {});
                                              return;
                                          }
                                          TrainedModel model;
                                          try {
                                              const Model::TrainResult ended = Model::finished(kept->desc, weights);
                                              model = reference_model_of(ended.weights, precision, kept->train, kept->desc.tile_length,
                                                                         kept->concurrency);
                                          } catch (const std::exception& e) {
                                              trained(codec_failure(SlideError::ENCODER_FAILED, std::string("the device's model did not end: ") + e.what()), {});
                                              return;
                                          }
                                          trained(Result::success(), std::move(model));
                                      });
        } catch (const std::exception& e) {
            trained(codec_failure(SlideError::ENCODER_FAILED, std::string("the reference model did not train on the device: ") + e.what()), {});
        }
    };
#else
    return [precision](const ModelTrainingInfo& info, ModelTrained trained) {
        TrainedModel model;
        try {
            const auto train = training_tiles(info.train), held = training_tiles(info.held_out);
            const Model::TrainResult result = Model::train({.train = train, .held_out = held, .tile_length = info.tile_length,
                                                                .threads = std::max(1U, info.concurrency)});
            model = reference_model_of(result.weights, precision, info.train, info.tile_length, info.concurrency);
        } catch (const std::exception& e) {
            trained(codec_failure(SlideError::ENCODER_FAILED, std::string("the reference model did not train: ") + e.what()), {});
            return;
        }
        trained(Result::success(), std::move(model));
    };
#endif
}


CipherCodebook fit_cipher_codebook (std::span<const ModelSample> train, std::span<const std::vector<float>> corrections,
                                    std::uint32_t tile_length, std::uint32_t entries, double lambda, std::uint32_t threads)
{
    if (corrections.size() != train.size())
        throw std::invalid_argument(std::to_string(corrections.size()) + " tiles' corrections for " + std::to_string(train.size()) + " samples");
    const std::size_t cells = Model::cells_of(tile_length);
    std::vector<float> residuals(train.size() * cells * Codebook::VALUES);
    for (std::size_t t = 0; t < train.size(); ++t)
        cell_residuals(train[t].decoded, train[t].source, corrections[t], tile_length, &residuals[t * cells * Codebook::VALUES]);
    Codebook::Fitted fitted = Codebook::fit(residuals, entries, lambda, Codebook::SEED, threads);
    RansTable table(fitted.precision, fitted.frequencies);
    return {.fitted = std::move(fitted), .table = std::move(table)};
}

CodedTile code_tile (const CipherCodebook& codebook, std::span<const float> corrections, std::span<const std::uint8_t> decoded,
                     std::span<const std::uint8_t> source, std::uint32_t tile_length, double lambda, std::uint8_t lanes)
{
    const std::size_t cells = Model::cells_of(tile_length);
    std::vector<float> residuals(cells * Codebook::VALUES);
    cell_residuals(decoded, source, corrections, tile_length, residuals.data());
    CodedTile coded;
    coded.indices.resize(cells);
    if (Codebook::choose(codebook.fitted, residuals, lambda, coded.indices) == 0) return coded;   // every cell entry 0: no stream
    std::vector<std::uint8_t> scratch(rans_scratch_bytes(cells, lanes));   // the worst case, a refill a cell
    coded.lanes.resize(lanes);
    encode_rans_lanes(codebook.table, coded.indices, scratch, coded.lanes);
    // The lanes copied into a buffer of their own size, the scratch released with this call.
    std::size_t total = 0;
    for (const auto lane : coded.lanes) total += lane.size();
    coded.bytes.resize(total);
    std::size_t at = 0;
    for (auto& lane : coded.lanes) {
        std::ranges::copy(lane, coded.bytes.begin() + static_cast<std::ptrdiff_t>(at));
        lane = std::span<const std::uint8_t>(coded.bytes.data() + at, lane.size());
        at += lane.size();
    }
    return coded;
}

} // namespace IrisSlide
