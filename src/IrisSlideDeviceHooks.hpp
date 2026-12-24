// Copyright (c) 2026 Aptix Bio
//
/**
 * @file IrisSlideDeviceHooks.hpp
 * @brief The device hooks a parent build defines: the slide's model run, trained and coded on its GPU device, and the
 * encoder's tiles held there (DeviceHooks_45.4, DeviceInference_45.27, DeviceTrainer_45.28). Each hook below states what
 * it is asked to do and what it returns; how a parent build does it is the parent's own.
 *
 * RTM Encode_29
 *
 * ARCHITECTURE D42, amended 2026-12-11: a build of Iris-Slide whose parent names its device library
 * (IRIS_SLIDE_DEVICE_CMAKE, which sets IRIS_CORE_DEVICE_ACTIVE) runs the slide's model on the parent build's own GPU
 * device, through the hooks a parent build defines here, in place of ONNX Runtime; the open build compiles no call to
 * them and makes no GPU device (D48).
 *
 * The device's hook corrects the encoder's batches as they are, RGB8 tiles in and float corrections out
 * (DeviceModel::correct, a ModelInference), with no packing into the contract's tensors on the CPU (amended 2026-12-14 by
 * the maintainer: the shared tensor path of 2026-12-11, which no parent used, is removed). The hook names the batch its
 * dispatch runs fastest at, and the encoder hands it the finest tiles that many a call; its corrections are held to D40's
 * tolerance of the CPU's (MODEL_AGREEMENT).
 *
 * The reference model trains there too, to the CPU trainer's own schedule (Model::training_schedule): the training tiles
 * as their RGB8, each step's tiles and Adam scalars, the loss's scale and the starting weights, made by the code the CPU
 * trainer steps on, so only the arithmetic moves to the device; the weights it hands back are quantized, scored, folded
 * and written by the CPU trainer's own code.
 *
 * The Iris Slide Encoder is licensed under the MIT software license.
 */
#ifndef IrisSlideDeviceHooks_hpp
#define IrisSlideDeviceHooks_hpp
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>
#include "IrisSlideEncoderCipher.hpp"
#include "IrisSlideModel.hpp"

namespace IrisSlide {
/// RTM Encode_34: a tile held in the parent build's device memory, named by the device; NO_TILE_SLOT for none.
using TileSlot = std::uint32_t;
constexpr TileSlot NO_TILE_SLOT = ~0u;

/// RTM Encode_39: a batch of finest tiles coded on the device after the model: `tiles` tiles as decoded
/// and as the source holds them, each RGB8 row-major, back to back, or, where `slots` is given, each tile's slot holding
/// both on the device (DeviceTiles_47.8); written before done: each 4 x 4 cell's codebook
/// entry (cells row-major, tile after tile), each tile's squared error drawn with the model and with the codebook, and
/// the same weighted by each value's tissue weight (Model::tissue_weight), with the weights' sum (TissueWeighted_47.7).
struct CodeBatch {
    std::uint32_t                  tiles = 0;
    std::span<const TileSlot>      slots;
    std::span<const std::uint8_t>  decoded;
    std::span<const std::uint8_t>  source;
    std::span<std::uint16_t>       indices;
    std::span<std::uint64_t>       model_squared;
    std::span<std::uint64_t>       drawn_squared;
    std::span<double>              model_tissue_squared;
    std::span<double>              drawn_tissue_squared;
    std::span<std::uint64_t>       tissue_weight;
};
/// A run of the model and the codebook's pick on a CodeBatch, refused and completed as a ModelInference is.
using ModelCode = std::function<Result(const CodeBatch& batch, InferenceDone on_coded)>;
/// The pick made with a fitted codebook, into @p code: each entry's 48 applied values, then each entry's bits, at
/// `lambda`; refused, @p code untouched, naming what the device refuses. Lets no exception out (DeviceHooksResult_45.39).
using CodeWith = std::function<Result(std::span<const float> applied, std::span<const float> bits, float lambda, ModelCode& code)>;

/// RTM Encode_34: pixels where the device left them, valid while `holder` is kept. The device reuses their memory
/// once every holder of it is let go, so a consumer copies what it keeps, off the device's thread, and lets go.
struct HeldPixels {
    std::shared_ptr<const void>   holder;
    std::span<const std::uint8_t> pixels;
};

/// RTM Encode_34: a rectangle of a source frame written into a base tile: frame pixels (frame_x, frame_y),
/// `width` x `height`, to (tile_x, tile_y) of the tile the caller names `tile` (its own key, the same for every piece of
/// one tile). The device whitens a tile's slot the first time a piece names it, so what no frame covers is white.
struct FramePiece {
    std::uint32_t tile = 0;
    std::uint32_t frame_x = 0, frame_y = 0;
    std::uint32_t tile_x = 0, tile_y = 0;
    std::uint32_t width = 0, height = 0;
};
/// One frame for the device's tiles: its HTJ2K codestream, decoded on the device, or its pixels decoded already
/// (interleaved RGB8, the batch's columns x rows), and the pieces it writes. The spans stay valid until the batch's
/// completion is called.
struct FrameWrite {
    std::span<const std::uint8_t> codestream;
    std::span<const std::uint8_t> rgb;
    std::span<const FramePiece>   pieces;
};
/// What a frame batch wrote: a flag a frame, 1 where its pieces are written and 0 where the device did not decode its
/// codestream (a part of HTJ2K its stages do not take), whose pixels the caller writes again; and each piece's tile's
/// slot, the batch's pieces in order.
struct FramesWritten {
    std::vector<std::uint8_t> written;
    std::vector<TileSlot>     slots;
};
/// The tiles along each side of the window below a tile reduced 2x: the 2 under it and the bicubic halo's one each side.
constexpr std::uint32_t REDUCE_WINDOW_SIDE = 4;
/// A tile above the base reduced on the device (D15's reduction, the same bytes as reduce_2x): the slots of its window
/// below, rows and columns from (first_column, first_row), REDUCE_WINDOW_SIDE x REDUCE_WINDOW_SIDE row-major,
/// NO_TILE_SLOT outside the layer below; the layer below's size and this layer's, and the tile's column and row.
struct TileReduce {
    std::array<TileSlot, std::size_t{REDUCE_WINDOW_SIDE} * REDUCE_WINDOW_SIDE> window {};
    std::uint32_t            first_column = 0, first_row = 0;
    std::uint32_t            below_width = 0, below_height = 0;
    std::uint32_t            width = 0, height = 0;
    std::uint32_t            column = 0, row = 0;
};
/// What a tile's encode on the device asks to have back beside its stream: nothing more; its reconstruction's squared
/// error against its source, plain and tissue-weighted (TissueWeighted_47.7); or those and both its tiles on the host (its
/// source, then its reconstruction, each RGB8), for a caller that scores them itself.
enum class TileScore : std::uint8_t { NONE, SCORED, SCORED_WITH_PIXELS };
/// A tile's encode: its stream, a whole AV1 temporal unit, and the scores TileScore asked for. A failed encode's
/// Result, the completion's first argument, names what the device met, with no stream.
struct TileEncoded {
    std::vector<std::uint8_t> stream;
    std::uint64_t             squared = 0;
    double                    tissue_squared = 0.0;
    std::uint64_t             tissue_weight = 0;
    HeldPixels                pixels;
};
/// RTM Encode_34: the encoder's tiles held by the parent build through the hooks below, each tile named by its slot.
/// Each call is an API boundary that lets no exception out (DeviceHooksResult_45.39): it hands its work over and returns
/// success, its completion then called once, later, from the device's thread; or it refuses the work, returning a failed
/// Result naming why, and never calls its completion. Any thread, several at once.
struct DeviceTiles {
    /// Frames written into base tiles, at most `frames_max` a batch, each `columns` x `rows`.
    std::function<Result(std::uint32_t columns, std::uint32_t rows, std::span<const FrameWrite> frames,
                         std::function<void(Result result, FramesWritten written)> on_written)> write_frames;
    /// A tile above the base made from its window below, into a slot of its own.
    std::function<Result(const TileReduce& reduce, std::function<void(Result result, TileSlot slot)> on_reduced)> reduce;
    /// A tile encoded as AV1 at q-index @p qindex (0-255) from its slot, its slot read in place.
    std::function<Result(TileSlot slot, std::uint32_t qindex, TileScore score,
                         std::function<void(Result result, TileEncoded encoded)> on_encoded)> encode;
    /// A slot let go: the caller's last use of it is complete. It cannot fail, so it returns nothing; it lets no
    /// exception out.
    std::function<void(TileSlot slot)> release;
    std::uint32_t frames_max = 0;
    std::uint32_t slots_max = 0;   ///< the most tiles the device holds at once, which the caller keeps its tiles within
    /// The multiple of columns a source's frames must be for write_frames to take them; the encoder passes a source whose
    /// frames are not over to the next tier.
    std::uint32_t frame_columns_multiple = 1;
};

/// Whether this build runs the slide's model through the device hook.
constexpr bool is_device_hooks_built () noexcept
{
#if IRIS_CORE_DEVICE_ACTIVE
    return true;
#else
    return false;
#endif
}
} // namespace IrisSlide

#if IRIS_CORE_DEVICE_ACTIVE
namespace IrisSlide::device_hooks {
/// A model on the parent build's device: its run and the tiles a call it runs fastest at, 1 to INFERENCE_BATCH_MAX.
struct DeviceModel {
    /// RTM Encode_29: the model's run on the encoder's batches as they are, RGB8 tiles in and float corrections out.
    ModelInference  correct = nullptr;
    std::uint32_t   batch_tiles = 1;
    /// RTM Encode_39: where set, the codebook's pick on the device too, once a codebook is fitted.
    CodeWith        code_with = nullptr;
};

/// The slide's model @p onnx, any trainer's, a MODEL_CONTRACT_RGB_CORRECTIONS graph read only during the call, made on
/// the parent build's device for tiles @p tile_length a side, into @p model; refused, @p model untouched, naming what the
/// device refuses (a graph its kernels cannot run). Defined by the parent build, which lets no exception out (a boundary,
/// DeviceHooksResult_45.39); any thread.
[[nodiscard]] Result model_inference (std::span<const std::uint8_t> onnx, std::uint32_t tile_length, DeviceModel& model) noexcept;

/// A device trainer's completion: call it once, from any thread, before the trainer returns or after, with the Result
/// first and the trained weights, not yet quantized.
using WeightsTrained = std::function<void(Result result, const Model::Weights& weights)>;

/// Trains the reference model on the parent build's device to @p recipe, for tiles @p tile_length a side, on the training
/// tiles @p decoded and @p source (RGB8 row-major, tile after tile, as decoded and as the source holds them): from
/// schedule.start, each step s over every cell of the tiles schedule.step_tiles names, [recipe.tiles, 48, cells, cells],
/// the CPU trainer's forward pass, its loss scaled by schedule.loss_scale and each pixel's by its tissue weight (Model::tissue_weight),
/// and Adam at schedule.adam[s]; then calls @p on_trained. A refusal is returned, naming why, and @p on_trained is then
/// never called; a successful Result says it will be called once. The tiles and the schedule (Model::training_schedule,
/// no tensors) last until @p on_trained is called, or until the call returns a refusal. Defined by the parent build,
/// which lets no exception out (a boundary, DeviceHooksResult_45.39); any thread.
[[nodiscard]] Result train_model (const Model::Recipe& recipe, std::uint32_t tile_length, std::span<const std::uint8_t> decoded,
                                  std::span<const std::uint8_t> source, const Model::TrainingPlan& schedule,
                                  WeightsTrained on_trained) noexcept;

/// RTM Encode_34: the encoder's tiles on the parent build's device for tiles @p tile_length a side, into @p tiles; refused,
/// @p tiles untouched, naming what the device lacks (no AV1 encode). Defined by the parent build, which lets no exception
/// out (a boundary, DeviceHooksResult_45.39); any thread.
[[nodiscard]] Result device_tiles (std::uint32_t tile_length, DeviceTiles& tiles) noexcept;
} // namespace IrisSlide::device_hooks
#endif

#endif /* IrisSlideDeviceHooks_hpp */
