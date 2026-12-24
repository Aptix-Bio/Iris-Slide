// Copyright (c) 2026 Aptix Bio
//
/**
 * @file IrisSlideEncoderCipher.hpp
 * @brief The cipher an encode trains and writes: the slide's model and codebook, and the types a
 * caller brings their own model through (EncoderTakesNetwork_32.5).
 *
 * RTM Encode_22
 *
 * ARCHITECTURE D33 to D38 (decided 2026-12-02): one encode writes the finished slide with its CIPHER
 * block. The encoder trains a model on the slide's own tiles (Iris-Slide's reference model by
 * default), fits a codebook of corrections to what the model leaves, picks each finest-layer tile's
 * corrections as it compresses the tile, and lays the cipher down before the tile table that points
 * at it, so the slide is sealed once. A caller may bring any model instead, trained by any
 * library, through a ModelTrainer: it is handed the samples and a completion, and calls the
 * completion once, Result first, from any thread, whenever training ends, as an Asio asynchronous
 * operation hands its result to a completion handler. The full reference is docs/slide_model.md.
 *
 * These types are Iris-Slide's own: the cipher is an encoder's concern, so they extend Iris-Headers'
 * EncoderDesc from here, through create_encoder's overload below, and Iris-Headers is unchanged.
 */
#ifndef IrisSlideEncoderCipher_hpp
#define IrisSlideEncoderCipher_hpp
#include <cstdint>
#include <functional>
#include <span>
#include <optional>
#include <vector>

#include "IrisSlideCore.hpp"
#include "IrisSlideEncode.hpp"

namespace IrisSlide {

/// One tile a slide's model is trained or scored on: the tile as a viewer decodes it and as the
/// source holds it, each `tile_length` x `tile_length` RGB8 in row order.
struct ModelSample {
    std::span<const std::uint8_t> decoded;
    std::span<const std::uint8_t> source;
};

/// What the encoder hands a slide's model trainer: the tiles it chose from the slide's finest
/// layer. The struct lasts for the trainer's call; the bytes its spans view last until the trainer's
/// completion is called, so a trainer that returns first keeps a copy of the struct.
struct ModelTrainingInfo {
    std::uint32_t                  tile_length = 0;   ///< every sample's edge in pixels, a multiple of 4
    std::span<const ModelSample>   train;             ///< the tiles to train on, every one (none is held out, decided 2026-12-13)
    std::uint32_t                  concurrency = 1;   ///< the encode's worker threads, which the trainer may use
};

// RTM Encode_29
/// A batch of decoded tiles handed to a model's inference: `tiles` whole tiles one after another in
/// `decoded`, each `tile_length` x `tile_length` RGB8 in row order, and as many floats in `corrections`
/// for the inference to write: for each value, the amount in 0..1 a viewer adds to the value / 255
/// before it clamps, in the same order. The spans stay valid until the inference's completion is called;
/// the struct itself is valid only during the call, so an inference that completes later copies it.
struct InferenceBatch {
    std::uint32_t                 tile_length = 0;
    std::uint32_t                 tiles = 0;
    std::span<const std::uint8_t> decoded;
    std::span<float>              corrections;
};

// RTM Encode_29
/// An inference's completion: call it once, with the inference's Result, after the batch's corrections
/// are written, from any thread, at any time after the inference is called, before it returns or after.
/// A failed Result fails the encode with its message; a second call does nothing; a call after the
/// encode was interrupted or the encoder dropped reaches nothing.
using InferenceDone = std::function<void(Result result)>;

// RTM Encode_29
/// A model's inference over a batch of decoded tiles (InferenceBatch). It may return before it
/// completes, as an asynchronous operation's initiating function does, so no encoder thread waits on a
/// device; the encoder goes on from @p on_inferred. It is an API boundary: it lets no exception out, and
/// returns a failed Result naming why when it refuses the batch, in which case it never calls
/// @p on_inferred; a successful Result says @p on_inferred will be called once (DeviceHooksResult_45.39).
/// The encoder calls it on its worker threads, several at
/// once, so it must be safe to call concurrently. The encoder holds it only while its tasks may call it:
/// until every tile is drawn, or, for an encode that fails or is interrupted, until the last batch it
/// was handed has completed or the call that handed it has returned, whichever is later. An inference
/// that holds the Encoder that calls it keeps that encoder alive until then; when that release drops the
/// encoder's last handle, the encoder is destroyed on a thread of its own, since its pool cannot be
/// destroyed from one of its own workers.
using ModelInference = std::function<Result(const InferenceBatch& batch, InferenceDone on_inferred)>;

// RTM Encode_29
/// The most tiles a model's inference may take a call (TrainedModel::batch_tiles): a batch the encoder
/// holds in memory as decoded tiles and their corrections, about 0.98 MB a 256 tile.
constexpr std::uint32_t INFERENCE_BATCH_MAX = 256;

/// What a trainer hands back: the model the slide carries, a serialized ONNX ModelProto that meets
/// the Iris File Extension's MODEL_CONTRACT_RGB_CORRECTIONS (input `tiles` and output `corrections`,
/// each [N, 48, H, W] fp16: a tile as 4 x 4 cells of 48 channels, the value / 255 in and its
/// correction out), its inference, and the batch its inference takes. Without `correct` the slide
/// carries the model alone and no codebook, since the codebook is fitted to the model's output.
struct TrainedModel {
    std::vector<std::uint8_t> onnx;
    ModelInference            correct = nullptr;
    /// RTM Encode_29: the tiles the encoder hands `correct` a call, 1 to INFERENCE_BATCH_MAX: the finest layer's tiles in
    /// groups of this many in row-major order, the last group of a layer and of the samples fewer: the
    /// batch the inference runs fastest at, [N, 48, H, W] in the contract's terms (8 for ONNX Runtime's CPU
    /// run, measured; a device's inference names its own).
    std::uint32_t             batch_tiles = 1;
};

/// A trainer's completion: call it once, with the trainer's Result first and the model, from any
/// thread, at any time after the trainer is called. A failed Result fails the encode with its
/// message; a second call does nothing; a call after the encode was interrupted or the encoder
/// dropped reaches nothing.
using ModelTrained = std::function<void(Result result, TrainedModel model)>;

/// A slide's model trainer: given the samples, it trains a model by any means and any library
/// (libtorch, ONNX Runtime training, a remote service) and calls @p trained when done. It may return
/// before training ends, as an asynchronous operation's initiating function does, so no encoder
/// thread waits on it; the encoder goes on from @p trained. It is an API boundary: it lets no exception
/// out, and returns a failed Result naming why when it refuses to train, in which case it never calls
/// @p trained; a successful Result says @p trained will be called once (DeviceHooksResult_45.39).
/// The encoder lets go of it as it calls it,
/// or, when it never calls it (no tissue to train on, or an encode that ended first), when the encode
/// ends, so a trainer that holds the Encoder that calls it keeps that encoder alive for its call alone.
/// An encoder never started holds its trainer, since it may yet be started; a trainer that holds such
/// an encoder keeps both alive until the encoder is started and its encode ends, so a caller that may
/// drop an encoder unstarted gives its trainer no handle to it.
using ModelTrainer = std::function<Result(const ModelTrainingInfo& info, ModelTrained trained)>;

/// Which model an encode trains for the slide's cipher.
enum class EncoderModel : std::uint8_t {
    MODEL_NONE,        ///< no cipher: the slide's tiles are drawn as decoded
    MODEL_REFERENCE,   ///< Iris-Slide's reference model, trained by the encoder (the default)
    MODEL_CALLER,      ///< the caller's, from EncoderCipher::trainer
};

/// The precision of the reference model's arithmetic (D41): its graph's tensors are the IFE
/// contract's binary16 either way.
enum class ModelPrecision : std::uint8_t {
    MODEL_FP16,    ///< fp16 Convs, as the model trains
    MODEL_UINT8,   ///< quantized: QuantizeLinear to uint8, QLinearConv with int8 weights, DequantizeLinear: its integer
                   ///< arithmetic gives the same corrections, and so the same slide, on every machine
};

/// The codebook size and rate an encode's cipher takes when the caller names none (16 entries, decided 2026-12-02; lambda
/// 10 since 2026-12-13, the knee of a sweep of tissue-weighted PSNR against size on RMS2402 and RMS2272 once the pick
/// weighed each value by its tissue weight, where 30 left the codebook almost unused), and the most the model trains on:
/// every tile of the candidates' grid (24 x 24) with tissue, none held out (the model fitted to its own slide on purpose,
/// decided 2026-12-13).
constexpr std::uint32_t CODEBOOK_ENTRIES_DEFAULT = 16;
constexpr float         CODEBOOK_LAMBDA_DEFAULT  = 10.F;
constexpr std::uint32_t MODEL_SAMPLES_DEFAULT  = 576;

/// The cipher an encode lays down in the slide before the tile table that points at it.
struct EncoderCipher {
    EncoderModel     model            = EncoderModel::MODEL_REFERENCE;
    /// The reference model's precision; a caller's model (MODEL_CALLER) brings its own, so one set with any other
    /// model is refused naming it. Unset, it is MODEL_FP16 (decided 2026-12-14); MODEL_UINT8, the quantized model, gives
    /// the same slide on every machine (D41).
    std::optional<ModelPrecision> precision {};
    /// Codebook entries, entry 0 the zero correction; 0 writes the model alone.
    std::uint32_t    codebook_entries = CODEBOOK_ENTRIES_DEFAULT;
    /// The rate's weight: a cell takes the entry least in squared error (8-bit units, over its 48
    /// values) plus lambda times the entry's bits.
    float            codebook_lambda  = CODEBOOK_LAMBDA_DEFAULT;
    std::uint32_t    samples          = MODEL_SAMPLES_DEFAULT;     ///< the grid's tissue tiles, best first, none held out
    ModelTrainer     trainer          = nullptr;                   ///< required with MODEL_CALLER, null otherwise
    /// Run the trained model through ONNX Runtime before it is embedded: it must load, take and give
    /// the contract's tensors, and agree with its `correct` on the samples the codebook is fitted to. Needs a build
    /// configured with IRIS_SLIDE_ONNX_RUNTIME=ON; refused otherwise.
    bool             validate         = false;
    /// RTM Encode_25 (ScoreOnce_45.5): score the finest layer's SSIM against the source too, as decoded, with the model
    /// and as drawn, and write it in the encode's log (`decoded_ssim`, `network_ssim`, `codebook_ssim`, `final_ssim`);
    /// PSNR is always scored. Off by default, since SSIM cost an encode more than its model's inference (decided
    /// 2026-12-11); computed by ONNX Runtime, so it needs a build configured with IRIS_SLIDE_ONNX_RUNTIME=ON, and is
    /// refused otherwise. Read with any model, MODEL_NONE included.
    bool             log_ssim         = false;
};

// RTM Encode_22
/// create_encoder with the slide's cipher: as create_encoder(desc, encoder), which writes the
/// reference model's cipher, with @p cipher in its place. Refuses, naming the value, a cipher the
/// encoder cannot honor: MODEL_CALLER with no trainer, or a trainer with another model;
/// MODEL_UINT8 with a model other than the reference one; a
/// codebook of 1 entry or more than 65,536; a lambda not finite and at least 0; no samples; `validate`
/// or `log_ssim` in a build without ONNX Runtime.
[[nodiscard]] IRIS_EXPORT Result create_encoder (const EncoderDesc& desc, const EncoderCipher& cipher, Encoder& encoder) noexcept;

} // namespace IrisSlide
#endif /* IrisSlideEncoderCipher_hpp */
