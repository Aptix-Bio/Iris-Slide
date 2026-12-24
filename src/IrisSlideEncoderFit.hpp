// Copyright (c) 2026 Aptix Bio
//
/**
 * @file IrisSlideEncoderFit.hpp
 * @brief What the encoder does for a slide's cipher (TrainingSamples_32.4, CodebookFit_32.9):
 * choose the tiles a model trains on, train the reference model or hand the samples to the
 * caller's trainer, fit the codebook to the trained model's residual, and pick and code each
 * finest-layer tile's indices as the tile is compressed.
 *
 * The parts, in the order an encode uses them (IrisSlideEncoder.cpp):
 * 1. check_cipher refuses a caller's EncoderCipher before the source is opened.
 * 2. tissue_score ranks a grid of candidate tiles (CIPHER_CANDIDATES_ACROSS a side); the best become the samples,
 *    each as RGB8 (rgb_of).
 * 3. reference_trainer, or the caller's ModelTrainer, trains on them; model_of turns trained weights into the ONNX
 *    model a slide carries, with its inference (tensor_inference over ONNX Runtime's run or a device's).
 * 4. fit_cipher_codebook fits the codebook to the residual the model leaves on the training samples.
 * 5. code_tile picks and codes each finest tile's indices; drawn_score scores the tile as a viewer draws it, and
 *    drawn_tile draws it where the tile itself is needed (SSIM).
 *
 * RTM Encode_21, Encode_22, Encode_23
 *
 * ARCHITECTURE D33 to D37 (decided 2026-12-02): one encode gives the finished slide with its
 * cipher. The model is Iris-Slide's reference model (IrisSlideModel.hpp) by default, or the
 * caller's (include/IrisSlideEncoderCipher.hpp): EncoderCipher::trainer is handed the samples and
 * a completion, which it calls once, Result first, from any thread and at any time, so a caller may
 * train with any library (libtorch, ONNX Runtime training, a service). The encoder waits on nothing
 * meanwhile: it goes on from the completion.
 *
 * The Iris Slide Encoder is licensed under the MIT software license.
 */
#ifndef IrisSlideEncoderFit_hpp
#define IrisSlideEncoderFit_hpp
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "IrisSlideEncoderCipher.hpp"
#include "IrisSlideDeviceHooks.hpp"
#include "IrisSlideFidelity.hpp"
#include "IrisSlideCodebook.hpp"
#include "IrisSlideRans.hpp"
#include "IrisSlideModel.hpp"

namespace IrisSlide {

/// The candidates' grid on the finest layer, at most this many a side: 576 tiles scored, every one with tissue trained on
/// (TissueWeighted_47.7, 2026-12-13: a single training pass over 256 to 1,024 grid tiles read up front was approved; 576
/// within that range was chosen with it, and measured only together with that day's other changes).
constexpr std::uint32_t CIPHER_CANDIDATES_ACROSS = 24;
/// The training samples, the most detailed first, the model's uint8 scales and the codebook are fitted to: the earlier
/// 64-sample fit, kept beside the larger training set (2026-12-13), whose cost grows with the samples; not measured on
/// its own.
constexpr std::size_t CODEBOOK_FIT_SAMPLES = 64;

/// Refuses an EncoderCipher the encoder cannot honor, naming the value: a model or precision the enumeration
/// does not hold; MODEL_CALLER with no trainer, or a trainer with another model; a precision with a model other
/// than MODEL_REFERENCE; and, for a slide with a model, a codebook of 1 entry or more than RANS_SYMBOLS_MAX (65,536),
/// a lambda that is not finite or is below 0, no samples, the reference model in a build with neither ONNX Runtime
/// nor the device hooks, and validation or SSIM in a build without ONNX Runtime.
void check_cipher (const EncoderCipher& cipher);

/// Whether this build runs a trained model through ONNX Runtime (IRIS_SLIDE_ONNX_RUNTIME).
bool is_validation_built () noexcept;


/// How much tissue detail a tile holds, for choosing the samples a model trains on: the mean
/// luminance step between neighboring pixels, over the pixels not near-white glass, times the share
/// of such pixels. 0 for a tile of glass alone. @p rgba is `length` x `length` RGBA8.
double tissue_score (std::span<const std::uint8_t> rgba, std::uint32_t length) noexcept;

/// The RGB8 of @p rgba, its alpha dropped.
std::vector<std::uint8_t> rgb_of (std::span<const std::uint8_t> rgba);

/// What ran the reference model, for the encode's log (written by the trainer and the model it makes, read once the
/// encode is done): the device or the CPU, and why the device was not used where it was built and refused or failed.
struct ModelRan {
    bool        device_trained = false;
    bool        device_inference = false;
    std::string inference_provider;   ///< RTM Encode_44: ONNX Runtime's provider where it ran the model; empty elsewhere
    std::string fallback;             ///< empty where nothing fell back
};

/// RTM Encode_39: what the reference trainer hands its encoder, which holds it alone: the model, and the device's pick
/// where the device's model offers one. A caller's trainer (MODEL_CALLER) hands back the model alone.
struct ReferenceModel {
    TrainedModel model;
    CodeWith     code_with = nullptr;
};
/// The reference trainer's completion: called once, as a ModelTrained is.
using ReferenceTrained = std::function<void(Result result, ReferenceModel model)>;
/// The reference trainer: trains on the samples and completes once, as a ModelTrainer does.
using ReferenceTrainer = std::function<void(const ModelTrainingInfo& info, ReferenceTrained trained)>;

/// Iris-Slide's reference model as a ModelTrainer: trains on the samples to IrisSlideModel.hpp's recipe, on the CPU
/// (`info.concurrency` threads) before it returns, or on the parent build's device where the device hooks are built
/// (DeviceTrainer_45.28), completing from the device's completion; then completes with its ONNX model and its inference.
ReferenceTrainer reference_trainer (ModelPrecision precision, std::shared_ptr<ModelRan> ran = nullptr);
/// The tiles a step of the device's training takes (TissueWeighted_47.7, 2026-12-13), against the CPU recipe's 2, so the
/// device sees each sample four times as often in the same steps (recorded for the maintainer's decision, WBS
/// DeviceStepTiles_47.19).
constexpr std::uint32_t DEVICE_TILES_PER_STEP = 8;


/// Trained reference-model weights as the model a slide carries: the folded graph as ONNX, and its
/// inference for tiles of @p tile_length: the parent build's device's run of that graph where the device hook is
/// built, else ONNX Runtime's on its CPU provider (none in a build with neither). What any trainer of the reference
/// model hands back, the reference trainer's and a caller's (MODEL_CALLER) alike. Throws naming what the device or
/// ONNX Runtime refused.
/// Where @p pick is given, it is set to the device's pick when the device's model offers one.
TrainedModel model_of (const Model::Weights& weights, std::uint32_t tile_length, ModelRan* ran = nullptr, CodeWith* pick = nullptr);
/// The quantized graph as the slide carries it, with its run as model_of's above: in ONNX Runtime, ONNX's integer
/// arithmetic, exact (D41).
TrainedModel model_of (const Model::QuantizedGraph& graph, std::uint32_t tile_length, ModelRan* ran = nullptr, CodeWith* pick = nullptr);

/// One run of the slide's model on the contract's tensors: `tiles` tiles `tile_length` a side, `input` the contract's
/// input [tiles, 48, cells, cells] binary16 bits (each value / 255, Model::to_contract's layout) and `corrections` as
/// many binary16 values for the run to write, the contract's output. The spans stay valid until the run's completion
/// is called; the struct itself only during the call.
struct TensorBatch {
    std::uint32_t                  tiles = 0;
    std::uint32_t                  tile_length = 0;
    std::span<const std::uint16_t> input;
    std::span<std::uint16_t>       corrections;
};

/// A run of the slide's model on a TensorBatch: refused by its Result and completed through @p on_inferred as a
/// ModelInference is, letting no exception out. Called on the encoder's workers, several at once.
using TensorInference = std::function<Result(const TensorBatch& batch, InferenceDone on_inferred)>;

// RTM Encode_29 (DeviceInference_45.27)
/// @p run, the model's run on the contract's tensors (ONNX Runtime's), as a ModelInference for tiles
/// @p tile_length a side: each batch packed into the contract's input by Iris::SIMD's kernels, run, and its corrections
/// unpacked, the completion called once. A batch of another tile length or size, or a run that refuses it, is refused
/// with ENCODER_FAILED naming why; a run that fails, or a correction not finite, completes the batch with ENCODER_FAILED
/// naming it.
ModelInference tensor_inference (TensorInference run, std::uint32_t tile_length);


/// What the encoder keeps of a fitted codebook: the codebook and its rANS table.
struct CipherCodebook {
    Codebook::Fitted fitted;
    RansTable        table;
};

/// The codebook of @p entries at @p lambda fitted to the residual the model leaves on @p train, given
/// its @p corrections of each sample (in order, one a value): for each cell, the source less the
/// model's corrected cell, clamped to 0..255, on @p threads threads (the encode's concurrency). Throws
/// naming the failure of the fit, or corrections for another number of samples.
CipherCodebook fit_cipher_codebook (std::span<const ModelSample> train, std::span<const std::vector<float>> corrections,
                                    std::uint32_t tile_length, std::uint32_t entries, double lambda, std::uint32_t threads);

/// One tile's coded indices: its lanes' runs over `bytes`, which holds them back to back and nothing more, since a
/// tile is kept until the slide is sealed; no lanes for a tile whose cells all take entry 0, whose
/// stream is then omitted. `indices` holds each cell's entry, cells row-major, for the
/// encode's scores (EncoderQualityLog_32.15); the encoder moves it out to score the tile and keeps the lanes alone.
struct CodedTile {
    std::vector<std::uint8_t>                 bytes;
    std::vector<std::span<const std::uint8_t>> lanes;
    std::vector<std::uint16_t>                indices;
};

/// Picks each cell's entry for one finest-layer tile and codes the indices: the tile as decoded
/// (@p decoded) corrected by @p corrections (the model's inference), against the source
/// (@p source), each RGB8 @p tile_length a side.
CodedTile code_tile (const CipherCodebook& codebook, std::span<const float> corrections, std::span<const std::uint8_t> decoded,
                     std::span<const std::uint8_t> source, std::uint32_t tile_length, double lambda, std::uint8_t lanes);

/// RTM Encode_39: code_tile's coding alone, for entries picked on the device: @p indices coded into
/// @p lanes rANS lanes under @p codebook's table; no lanes where every cell takes entry 0.
CodedTile code_indices (const CipherCodebook& codebook, std::vector<std::uint16_t> indices, std::uint8_t lanes);

// RTM Encode_25
/// The tile a viewer draws before its slot format: each value of @p decoded plus 255 times its
/// correction, plus, given @p codebook, the entry @p indices names for its cell at the value's place,
/// clamped once to 0..255 and rounded to nearest, as a viewer adds both before it clamps and stores
/// RGBA8. RGB8, @p tile_length a side; @p corrections one a value, @p indices one a cell.
std::vector<std::uint8_t> drawn_tile (std::span<const std::uint8_t> decoded, std::span<const float> corrections,
                                      const Codebook::Fitted* codebook, std::span<const std::uint16_t> indices,
                                      std::uint32_t tile_length);

// RTM Encode_25
/// The squared error of the tile drawn_tile draws against @p source, summed in the integers as Fidelity::score sums
/// it, without the tile itself being made (DrawnOnce_45.24): the drawn values walked a row at a time and scored as they
/// are drawn. The same Score as Fidelity::score(drawn_tile(...), source, tile_length).
Fidelity::Score drawn_score (std::span<const std::uint8_t> decoded, std::span<const float> corrections, const Codebook::Fitted* codebook,
                             std::span<const std::uint16_t> indices, std::span<const std::uint8_t> source, std::uint32_t tile_length);

} // namespace IrisSlide
#endif /* IrisSlideEncoderFit_hpp */
