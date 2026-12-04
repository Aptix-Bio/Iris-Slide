/**
 * @file IrisSlideEncoderCipher.hpp
 * @brief The cipher an encode trains and writes: the slide's network and codebook, and the types a
 * caller brings their own model through (NetworkTraining_32).
 *
 * RTM Encode_22
 *
 * ARCHITECTURE D33 to D38 (decided 2026-12-02): one encode writes the finished slide with its CIPHER block. The encoder trains a network on the slide's
 * own tiles (Iris-Slide's reference network by default), fits a codebook of corrections to what the
 * network leaves, picks each finest-layer tile's corrections as it compresses the tile, and lays the
 * cipher down before the tile table that points at it, so the slide is sealed once. A caller may bring any network instead, trained by any
 * library, through a NetworkTrainer: it is handed the samples and a completion, and calls the
 * completion once, Result first, from any thread, whenever training ends, as an Asio asynchronous
 * operation hands its result to a completion handler. The full reference is docs/slide_network.md.
 *
 * These types are Iris-Slide's own: the cipher is an encoder's concern, so they extend Iris-Headers'
 * EncoderDesc from here, through create_encoder's overload below, and Iris-Headers is unchanged.
 */
#ifndef IrisSlideEncoderCipher_hpp
#define IrisSlideEncoderCipher_hpp
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

#include "IrisSlideCore.hpp"

namespace IrisSlide {

/// One tile a slide's network is trained or scored on: the tile as a viewer decodes it and as the
/// source holds it, each `tile_length` x `tile_length` RGB8 in row order.
struct NetworkSample {
    std::span<const std::uint8_t> decoded;
    std::span<const std::uint8_t> source;
};

/// What the encoder hands a slide's network trainer: the tiles it chose from the slide's finest
/// layer. The struct lasts for the trainer's call; the bytes its spans view last until the trainer's
/// completion is called, so a trainer that returns first keeps a copy of the struct.
struct NetworkTrainingInfo {
    std::uint32_t                  tile_length = 0;   ///< every sample's edge in pixels, a multiple of 4
    std::span<const NetworkSample> train;             ///< the tiles to train on
    std::span<const NetworkSample> held_out;          ///< the tiles held out of training, to score on; may be none
    std::uint32_t                  concurrency = 1;   ///< the encode's worker threads, which the trainer may use
};

/// A network's corrections for one decoded tile: for each value of @p decoded (RGB8 in row order,
/// @p tile_length a side), the amount in 0..1 a viewer adds to the value / 255 before it clamps, into
/// @p corrections, in the same order. The encoder calls it on its worker threads, several at once, so
/// it must be safe to call concurrently; a failed Result fails the encode with its message. The
/// encoder holds it until every tile is drawn, or, for an encode that fails or is interrupted, until
/// the encoder is destroyed, since a tile task may still be calling it then; so it must not hold the
/// Encoder that calls it, which would keep that encoder alive and, released on one of the encoder's
/// own threads, could end it there.
using NetworkInference = std::function<Result(std::span<const std::uint8_t> decoded, std::uint32_t tile_length,
                                              std::span<float> corrections)>;

/// What a trainer hands back: the model the slide carries, a serialised ONNX ModelProto that meets
/// the Iris File Extension's MODEL_CONTRACT_RGB_CORRECTIONS (input `tiles` and output `corrections`,
/// each [N, 48, H, W] fp16: a tile as 4 x 4 cells of 48 channels, the value / 255 in and its
/// correction out), and its inference. Without `correct` the slide carries the network alone and no
/// codebook, since the codebook is fitted to the network's output.
struct NetworkModel {
    std::vector<std::uint8_t> onnx;
    NetworkInference          correct = nullptr;
};

/// A trainer's completion: call it once, with the trainer's Result first and the model, from any
/// thread, at any time after the trainer is called. A failed Result fails the encode with its
/// message; a second call does nothing; a call after the encode was interrupted or the encoder
/// dropped reaches nothing.
using NetworkTrained = std::function<void(Result result, NetworkModel model)>;

/// A slide's network trainer: given the samples, it trains a network by any means and any library
/// (libtorch, ONNX Runtime training, a remote service) and calls @p trained when done. It may return
/// before training ends, as an asynchronous operation's initiating function does, so no encoder
/// thread waits on it; the encoder goes on from @p trained. The encoder lets go of it once it has
/// called it; it must not hold the Encoder that calls it, which would keep that encoder alive for
/// the call and could end it on one of its own threads.
using NetworkTrainer = std::function<void(const NetworkTrainingInfo& info, NetworkTrained trained)>;

/// Which network an encode trains for the slide's cipher.
enum class EncoderNetwork : std::uint8_t {
    NETWORK_NONE,        ///< no cipher: the slide's tiles are drawn as decoded
    NETWORK_REFERENCE,   ///< Iris-Slide's reference network, trained by the encoder (the default)
    NETWORK_CALLER,      ///< the caller's, from EncoderCipher::trainer
};

/// The codebook size and rate an encode's cipher takes when the caller names none (decided
/// 2026-12-02: 16 entries at lambda 30, about half a bit a cell on the test slide), and the tissue
/// tiles it trains on, a quarter held out.
constexpr std::uint32_t CODEBOOK_ENTRIES_DEFAULT = 16;
constexpr float         CODEBOOK_LAMBDA_DEFAULT  = 30.F;
constexpr std::uint32_t NETWORK_SAMPLES_DEFAULT  = 64;

/// The cipher an encode lays down in the slide before the tile table that points at it.
struct EncoderCipher {
    EncoderNetwork   network          = EncoderNetwork::NETWORK_REFERENCE;
    /// Codebook entries, entry 0 the zero correction; 0 writes the network alone.
    std::uint32_t    codebook_entries = CODEBOOK_ENTRIES_DEFAULT;
    /// The rate's weight: a cell takes the entry least in squared error (8-bit units, over its 48
    /// values) plus lambda times the entry's bits.
    float            codebook_lambda  = CODEBOOK_LAMBDA_DEFAULT;
    std::uint32_t    samples          = NETWORK_SAMPLES_DEFAULT;   ///< tissue tiles chosen to train on, a quarter held out
    NetworkTrainer   trainer          = nullptr;                   ///< required with NETWORK_CALLER, null otherwise
    /// Run the trained model through ONNX Runtime before it is embedded: it must load, take and give
    /// the contract's tensors, and agree with its `correct` on the held-out samples. Needs a build
    /// configured with IRIS_SLIDE_VALIDATION=ON; refused otherwise.
    bool             validate         = false;
};

// RTM Encode_22
/// create_encoder with the slide's cipher: as create_encoder(desc, encoder), which writes the
/// reference network's cipher, with @p cipher in its place. Refuses, naming the value, a cipher the
/// encoder cannot honour: NETWORK_CALLER with no trainer, or a trainer with another network; a
/// codebook of 1 entry or more than 65,536; a lambda not finite and at least 0; no samples; `validate`
/// in a build without ONNX Runtime.
[[nodiscard]] IRIS_EXPORT Result create_encoder (const EncoderDesc& desc, const EncoderCipher& cipher, Encoder& encoder) noexcept;

} // namespace IrisSlide
#endif /* IrisSlideEncoderCipher_hpp */
