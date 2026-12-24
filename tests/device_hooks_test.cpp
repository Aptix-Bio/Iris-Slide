// Copyright (c) 2026 Aptix Bio
//
// RTM Encode_29
// DeviceHooks_45.4, DeviceInference_45.27, DeviceTrainer_45.28 (ARCHITECTURE D42, amended 2026-12-11): the encoder as a
// parent build that defines the device hooks compiles them (IRIS_CORE_DEVICE_ACTIVE=1, tests/CMakeLists.txt). They are
// defined here as a played device: its trainer checks the plan it is handed and completes from a thread of its own with
// the plan's starting weights, every output bias moved; the model it makes runs the contract's tensors in the device's
// batch and completes each batch from a thread of its own, as a GPU's would, with no correction at all. The tests check
// the reference model trains and runs there and nowhere else, and the slide carries the device's weights.
#include <algorithm>
#include <array>
#include <atomic>
#include <map>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include "IrisCore.hpp"
#include "IrisSlideCore.hpp"
#include "IrisSlideEncoder.hpp"
#include "IrisSlideEncoderCipher.hpp"
#include "IrisSlideDeviceHooks.hpp"
#include "IrisSlideEncoderFit.hpp"   // DEVICE_TILES_PER_STEP
#include "IrisSlideCell.hpp"
#if IRIS_SLIDE_VIDEO_EXT
#include "video-ext/IrisSlideVideoDevice.hpp"
#endif
#include "IrisBuffer.hpp"
#include "IrisSlideAv1Decode.hpp"
#include "IrisSlideAv1Tiles.hpp"
#include "IrisSlideFidelity.hpp"
#include "IrisSlideModel.hpp"
#include "IrisSlideReduce.hpp"
#include "encoder_log.hpp"
#include "encoder_test_support.hpp"
#include "tissue_source.hpp"

namespace {
using encoder_test::TissueSource;
constexpr std::uint32_t TILE = IrisSlide::RECUT_TILE;
/// The played device's batch: the finest tiles and the samples go to it this many a call.
constexpr std::uint32_t DEVICE_BATCH = 8;
/// The played device: the models made on it and the tile length each was made for, the tiles of each run and whether
/// its tensors were the contract's size, and the threads its runs complete on, joined when the device goes at the
/// program's end.
struct PlayedDevice {
    std::mutex                 mutex;
    std::vector<std::size_t>   models;   // the bytes of each model's graph
    std::vector<std::uint32_t> lengths;
    std::vector<std::uint32_t> calls;
    bool                       is_batch_sized = true;
    std::uint32_t              trainings = 0;
    bool                       is_plan_whole = true;   // every step's tiles and Adam scalars, the tiles as RGB8, from the recipe's start
    std::vector<std::uint8_t>  model;                  // the last model made on the device, its graph's bytes
    // RTM Encode_39: whether the models made offer the codebook's pick, the picks made with their codebook's entries, and
    // the tiles of each coded batch, whose tensors were whole.
    bool                       offers_pick = false;
    std::uint32_t              picks = 0;
    std::size_t                pick_entries = 0;
    bool                       is_pick_whole = true;   // each entry's applied values and its bits, at the cipher's lambda
    std::vector<std::uint32_t> coded;
    bool                       is_code_batch_whole = true;
    std::vector<std::thread>   threads;
    ~PlayedDevice()
    {
        for (std::thread& thread : threads) thread.join();
    }
};
PlayedDevice& device()
{
    static PlayedDevice played;
    return played;
}

/// The call a test has the played device refuse (DeviceHooksResult_45.39): it returns a failed Result naming
/// PLAYED_REFUSED and calls no completion. ENCODE_FAILS_UNNAMED has a tile's encode complete with a failed Result whose
/// message is empty, as a device that names nothing might.
enum class Refuses : std::uint8_t { NONE, WRITE_FRAMES, REDUCE, ENCODE, ENCODE_FAILS_UNNAMED, PICK, MODEL, TRAINING };
std::atomic<Refuses>& refuses()
{
    static std::atomic<Refuses> refused = Refuses::NONE;
    return refused;
}
/// What the played device says when it refuses a call (refuses()).
constexpr std::string_view PLAYED_REFUSED = "the played device refuses it";
Iris::Result played_refusal()
{
    return Iris::Result::failure(Iris::Domain::IRIS_SLIDE, IrisSlide::SlideError::ENCODER_FAILED, std::string(PLAYED_REFUSED));
}

/// The played device's tiles (RTM Encode_34): its slots in host memory, RGBA8 tiles, an empty one free; each frame piece's
/// tile key and the slot it named; and what each hook did, for the test to read. Its threads are the device's.
constexpr std::uint32_t PLAYED_FRAMES_MAX = 4;
constexpr std::uint32_t PLAYED_SLOTS_MAX = 256;
constexpr std::uint32_t PLAYED_QUALITY = 80;   // its AV1 tiles' quality: the device's own, which the caller's q-index names
constexpr std::uint8_t  WHITE = 255;
constexpr std::size_t   TILE_RGBA = std::size_t {TILE} * TILE * IrisSlide::RGBA_BYTES;
constexpr std::size_t   TILE_RGB = std::size_t {TILE} * TILE * IrisSlide::RGB_BYTES;
constexpr std::size_t   SCORED_PICTURES = 2;   // a scored tile's source and its reconstruction, side by side
struct PlayedTiles {
    std::mutex                                     mutex;
    std::atomic<bool>                              holds = false;
    std::vector<std::vector<std::uint8_t>>         slots;
    std::map<std::uint32_t, IrisSlide::TileSlot>   slot_of_key;
    std::uint32_t                                  frames_written = 0, frames_declined = 0, reductions = 0, encodes = 0, releases = 0;
    std::vector<std::thread>                       threads;
    ~PlayedTiles()
    {
        for (std::thread& thread : threads) thread.join();
    }
    /// The slots in use, under the caller's lock.
    std::size_t live() const noexcept
    {
        return std::size_t(std::ranges::count_if(slots, [](const std::vector<std::uint8_t>& slot) { return !slot.empty(); }));
    }
    /// A free slot holding @p tile, under the caller's lock.
    IrisSlide::TileSlot place(std::vector<std::uint8_t> tile)
    {
        const auto free = std::ranges::find_if(slots, [](const std::vector<std::uint8_t>& slot) { return slot.empty(); });
        if (free != slots.end()) {
            *free = std::move(tile);
            return IrisSlide::TileSlot(free - slots.begin());
        }
        slots.push_back(std::move(tile));
        return IrisSlide::TileSlot(slots.size() - 1);
    }
};
PlayedTiles& played_tiles()
{
    static PlayedTiles tiles;
    return tiles;
}

/// @p piece of @p frame, a frame @p columns pixels across, copied into its tile's @p slot as opaque RGBA8.
void copy_piece(const IrisSlide::FrameWrite& frame, const IrisSlide::FramePiece& piece, std::uint32_t columns, std::vector<std::uint8_t>& slot)
{
    for (std::uint32_t y = 0; y < piece.height; ++y)
        for (std::uint32_t x = 0; x < piece.width; ++x) {
            const std::uint8_t* from = &frame.rgb[((std::size_t {piece.frame_y} + y) * columns + piece.frame_x + x) * IrisSlide::RGB_BYTES];
            std::uint8_t* to = &slot[((std::size_t {piece.tile_y} + y) * TILE + piece.tile_x + x) * IrisSlide::RGBA_BYTES];
            std::copy_n(from, IrisSlide::RGB_BYTES, to);
            to[IrisSlide::RGB_BYTES] = IrisSlide::ALPHA_OPAQUE;
        }
}

/// @p frame written into @p tiles' slots under the caller's lock, each piece's slot named in @p written, a slot made white
/// the first time a piece names its tile; a frame handed over as a codestream alone is declined (written 0), so the
/// caller writes its pixels again, as a device whose stages do not take a part of HTJ2K declines it.
void write_frame(PlayedTiles& tiles, const IrisSlide::FrameWrite& frame, std::uint32_t columns, IrisSlide::FramesWritten& written)
{
    const bool is_pixels = !frame.rgb.empty();
    written.written.push_back(std::uint8_t {is_pixels});
    if (is_pixels) ++tiles.frames_written;
    else ++tiles.frames_declined;
    for (const IrisSlide::FramePiece& piece : frame.pieces) {
        if (!tiles.slot_of_key.contains(piece.tile)) tiles.slot_of_key[piece.tile] = tiles.place(std::vector<std::uint8_t>(TILE_RGBA, WHITE));
        const IrisSlide::TileSlot slot = tiles.slot_of_key[piece.tile];
        written.slots.push_back(slot);
        if (is_pixels) copy_piece(frame, piece, columns, tiles.slots[slot]);
    }
}

/// write_frames: each frame written into the slots (write_frame), completed from the device's own thread; refused while
/// the test has the device refuse it (refuses()).
Iris::Result played_write_frames(std::uint32_t columns, std::uint32_t /*rows*/, std::span<const IrisSlide::FrameWrite> frames,
                                 std::function<void(Iris::Result, IrisSlide::FramesWritten)> on_written) noexcept
{
    if (refuses().load() == Refuses::WRITE_FRAMES) return played_refusal();
    std::vector<IrisSlide::FrameWrite> held(frames.begin(), frames.end());   // the spans stay valid until on_written
    const std::lock_guard threads_lock(played_tiles().mutex);
    played_tiles().threads.emplace_back([columns, held = std::move(held), on_written = std::move(on_written)] {
        IrisSlide::FramesWritten written;
        {
            const std::lock_guard lock(played_tiles().mutex);
            for (const IrisSlide::FrameWrite& frame : held) write_frame(played_tiles(), frame, columns, written);
        }
        on_written(Iris::Result::success(), std::move(written));
    });
    return Iris::Result::success();
}

/// reduce: the window's slots gathered and reduced by D15's reduction (reduce_2x), white beyond the layer, into a slot;
/// refused while the test has the device refuse it (refuses()).
Iris::Result played_reduce(const IrisSlide::TileReduce& reduce, std::function<void(Iris::Result, IrisSlide::TileSlot)> on_reduced) noexcept
{
    if (refuses().load() == Refuses::REDUCE) return played_refusal();
    const std::lock_guard threads_lock(played_tiles().mutex);
    played_tiles().threads.emplace_back([reduce, on_reduced = std::move(on_reduced)] {
        PlayedTiles& tiles = played_tiles();
        std::array<std::vector<std::uint8_t>, std::size_t {IrisSlide::REDUCE_WINDOW_SIDE} * IrisSlide::REDUCE_WINDOW_SIDE> window;
        {
            const std::lock_guard lock(tiles.mutex);
            for (std::size_t at = 0; at < window.size(); ++at)
                if (reduce.window[at] != IrisSlide::NO_TILE_SLOT) window[at] = tiles.slots.at(reduce.window[at]);
        }
        std::vector<std::uint8_t> tile(TILE_RGBA);
        // A window the device cannot read (a slot missing where the layer has a tile) fails the reduction, as a device's would.
        try {
            std::vector<std::uint8_t> region(std::size_t {IrisSlide::REDUCE_REGION} * IrisSlide::REDUCE_REGION * IrisSlide::RGBA_BYTES);
            IrisSlide::gather_region(IrisSlide::LayerSize {.width = reduce.below_width, .height = reduce.below_height}, reduce.column, reduce.row,
                                     [&reduce, &window](std::uint32_t x, std::uint32_t y) {
                                         return std::span<const std::uint8_t>(
                                             window.at((y - reduce.first_row) * IrisSlide::REDUCE_WINDOW_SIDE + (x - reduce.first_column)));
                                     },
                                     region);
            IrisSlide::reduce_2x(region, tile);
            IrisSlide::whiten_beyond(IrisSlide::LayerSize {.width = reduce.width, .height = reduce.height}, reduce.column, reduce.row, tile);
        } catch (const std::exception& refused) {
            on_reduced(Iris::Result::failure(Iris::Domain::IRIS_SLIDE, IrisSlide::SlideError::ENCODER_FAILED, refused.what()), IrisSlide::NO_TILE_SLOT);
            return;
        }
        IrisSlide::TileSlot slot = IrisSlide::NO_TILE_SLOT;
        {
            const std::lock_guard lock(tiles.mutex);
            slot = tiles.place(std::move(tile));
            ++tiles.reductions;
        }
        on_reduced(Iris::Result::success(), slot);
    });
    return Iris::Result::success();
}

/// @p encoded's stream decoded and scored against its tile @p rgba, as a device scores a tile it encodes: the squared error,
/// and each pixel's weighted by its tissue weight (Model::tissue_weight) with the weights' sum; with
/// SCORED_WITH_PIXELS, the tile's RGB8 and its reconstruction's handed back too.
void score_played_tile(std::span<const std::uint8_t> rgba, IrisSlide::TileScore score, IrisSlide::TileEncoded& encoded)
{
    auto pixels = std::make_shared<std::vector<std::uint8_t>>(SCORED_PICTURES * TILE_RGB);   // its source, then its reconstruction
    for (std::size_t pixel = 0; pixel < std::size_t {TILE} * TILE; ++pixel)
        std::copy_n(&rgba[pixel * IrisSlide::RGBA_BYTES], IrisSlide::RGB_BYTES, &(*pixels)[pixel * IrisSlide::RGB_BYTES]);
    const std::span<std::uint8_t> source(pixels->data(), TILE_RGB), decoded(pixels->data() + TILE_RGB, TILE_RGB);
    IrisSlide::decode_av1_tile(encoded.stream, 0, TILE, Iris::FORMAT_R8G8B8, decoded);
    for (std::size_t at = 0; at < TILE_RGB; at += IrisSlide::RGB_BYTES) {
        const std::uint32_t weight = IrisSlide::Model::tissue_weight(source[at], source[at + 1], source[at + 2]);
        for (std::size_t channel = 0; channel < IrisSlide::RGB_BYTES; ++channel) {
            const std::int64_t e = std::int64_t {decoded[at + channel]} - std::int64_t {source[at + channel]};
            encoded.squared += std::uint64_t(e * e);
            encoded.tissue_squared += double(weight) * double(e * e);
        }
        encoded.tissue_weight += IrisSlide::RGB_BYTES * weight;
    }
    if (score == IrisSlide::TileScore::SCORED_WITH_PIXELS) encoded.pixels = IrisSlide::HeldPixels {.holder = pixels, .pixels = *pixels};
}

/// encode: the slot's tile through libaom at the device's quality, scored as the caller asks against the slot's pixels;
/// refused while the test has the device refuse it, and completed as failed with no message for ENCODE_FAILS_UNNAMED
/// (refuses()).
Iris::Result played_encode(IrisSlide::TileSlot slot, std::uint32_t /*qindex*/, IrisSlide::TileScore score,
                           std::function<void(Iris::Result, IrisSlide::TileEncoded)> on_encoded) noexcept
{
    if (refuses().load() == Refuses::ENCODE) return played_refusal();
    const std::lock_guard threads_lock(played_tiles().mutex);
    if (refuses().load() == Refuses::ENCODE_FAILS_UNNAMED) {
        played_tiles().threads.emplace_back([on_encoded = std::move(on_encoded)] {
            on_encoded(Iris::Result::failure(Iris::Domain::IRIS_SLIDE, IrisSlide::SlideError::ENCODER_FAILED, std::string()), {});
        });
        return Iris::Result::success();
    }
    played_tiles().threads.emplace_back([slot, score, on_encoded = std::move(on_encoded)] {
        PlayedTiles& tiles = played_tiles();
        std::vector<std::uint8_t> rgba;
        {
            const std::lock_guard lock(tiles.mutex);
            rgba = tiles.slots.at(slot);
            ++tiles.encodes;
        }
        IrisSlide::TileEncoded encoded;
        const std::span<const std::uint8_t> plane = rgba;
        encoded.stream = IrisSlide::encode_av1_tile(std::span(&plane, 1), PLAYED_QUALITY);
        if (score != IrisSlide::TileScore::NONE) score_played_tile(rgba, score, encoded);
        on_encoded(Iris::Result::success(), std::move(encoded));
    });
    return Iris::Result::success();
}

/// release: the slot freed and its key forgotten.
void played_release(IrisSlide::TileSlot slot) noexcept
{
    PlayedTiles& tiles = played_tiles();
    const std::lock_guard lock(tiles.mutex);
    tiles.slots.at(slot).clear();
    std::erase_if(tiles.slot_of_key, [slot](const auto& entry) { return entry.second == slot; });
    ++tiles.releases;
}

/// RTM Encode_39: @p batch coded as a device that picks entry 0, the zero correction, for every cell: the indices
/// written, and each tile's squared error and tissue-weighted error against its source, the same with the model (no
/// correction) and with the codebook.
void code_played_batch(const IrisSlide::CodeBatch& batch)
{
    const std::size_t tile_values = IrisSlide::Model::tile_bytes(TILE);
    std::fill(batch.indices.begin(), batch.indices.end(), std::uint16_t {0});
    for (std::size_t tile = 0; tile < batch.tiles; ++tile) {
        const auto decoded = batch.decoded.subspan(tile * tile_values, tile_values), source = batch.source.subspan(tile * tile_values, tile_values);
        std::uint64_t squared = 0, weights = 0;
        double tissue_squared = 0.0;
        for (std::size_t at = 0; at < tile_values; at += IrisSlide::RGB_BYTES) {
            const std::uint32_t weight = IrisSlide::Model::tissue_weight(source[at], source[at + 1], source[at + 2]);
            for (std::size_t channel = 0; channel < IrisSlide::RGB_BYTES; ++channel) {
                const std::int64_t e = std::int64_t {decoded[at + channel]} - std::int64_t {source[at + channel]};
                squared += std::uint64_t(e * e);
                tissue_squared += double(weight) * double(e * e);
            }
            weights += IrisSlide::RGB_BYTES * weight;
        }
        batch.model_squared[tile] = squared;   // entry 0 draws as the model does
        batch.drawn_squared[tile] = squared;
        batch.model_tissue_squared[tile] = tissue_squared;
        batch.drawn_tissue_squared[tile] = tissue_squared;
        batch.tissue_weight[tile] = weights;
    }
}

/// RTM Encode_39: the played device's pick with a fitted codebook, recorded, and its run: each batch checked whole and
/// coded (code_played_batch) from a thread of its own, as a GPU's would; refused while the test has the device refuse
/// it (refuses()).
Iris::Result played_pick(std::span<const float> applied, std::span<const float> bits, float lambda, IrisSlide::ModelCode& code) noexcept
{
    if (refuses().load() == Refuses::PICK) return played_refusal();
    {
        const std::lock_guard lock(device().mutex);
        ++device().picks;
        device().pick_entries = bits.size();
        device().is_pick_whole = !bits.empty() && applied.size() == bits.size() * IrisSlide::Model::OUTPUTS &&
                                 lambda == float(IrisSlide::CODEBOOK_LAMBDA_DEFAULT);
    }
    code = [](const IrisSlide::CodeBatch& batch, IrisSlide::InferenceDone on_coded) noexcept {
        const std::lock_guard lock(device().mutex);
        device().coded.push_back(batch.tiles);
        const std::size_t bytes = std::size_t {batch.tiles} * IrisSlide::Model::tile_bytes(TILE);
        const std::size_t cells = std::size_t {batch.tiles} * IrisSlide::Model::cells_of(TILE);
        device().is_code_batch_whole = device().is_code_batch_whole && batch.slots.empty() && batch.decoded.size() == bytes &&
                                       batch.source.size() == bytes && batch.indices.size() == cells && batch.model_squared.size() == batch.tiles &&
                                       batch.tissue_weight.size() == batch.tiles;
        device().threads.emplace_back([batch, on_coded = std::move(on_coded)] {
            code_played_batch(batch);
            on_coded(Iris::Result::success());
        });
        return Iris::Result::success();
    };
    return Iris::Result::success();
}

/// The squared error of two RGBA tiles' color channels, their alpha left out.
double squared_error_rgb (std::span<const std::uint8_t> expected, std::span<const std::uint8_t> got)
{
    double squared = 0.0;
    for (std::size_t at = 0; at < expected.size(); ++at) {
        if (at % IrisSlide::RGBA_BYTES == IrisSlide::RGB_BYTES) continue;   // alpha
        const double e = double(expected[at]) - double(got[at]);
        squared += e * e;
    }
    return squared;
}
} // namespace

// The hook, as a parent build defines it: every run writes zeros, no correction at all; refused while the test has the
// device refuse it (refuses()).
namespace IrisSlide::device_hooks {
Result model_inference(std::span<const std::uint8_t> onnx, std::uint32_t tile_length, DeviceModel& model) noexcept
{
    if (refuses().load() == Refuses::MODEL) return played_refusal();
    bool offers_pick = false;
    {
        const std::lock_guard lock(device().mutex);
        device().models.push_back(onnx.size());
        device().model.assign(onnx.begin(), onnx.end());
        device().lengths.push_back(tile_length);
        offers_pick = device().offers_pick;
    }
    model = {.correct = [](const InferenceBatch& batch, InferenceDone on_inferred) noexcept {
                const std::lock_guard lock(device().mutex);
                device().calls.push_back(batch.tiles);
                const std::size_t pixels = std::size_t{batch.tiles} * batch.tile_length * batch.tile_length;
                const std::size_t values = std::size_t{batch.tiles} * 48 * Model::cells_of(batch.tile_length);
                device().is_batch_sized = device().is_batch_sized && batch.decoded.size() == pixels * 3 && batch.corrections.size() == values;
                device().threads.emplace_back([batch, on_inferred = std::move(on_inferred)] {
                    std::fill(batch.corrections.begin(), batch.corrections.end(), 0.0F);
                    on_inferred(Iris::Result::success());
                });
                return Iris::Result::success();
            },
            .batch_tiles = DEVICE_BATCH,
            .code_with = offers_pick ? CodeWith(played_pick) : CodeWith(nullptr)};
    return Iris::Result::success();
}

/// The played device's trained weights: the plan's start with every output bias at OUTPUT_BIAS, so the slide's graph
/// shows which weights it was made from.
constexpr float OUTPUT_BIAS = 0.25F;
Model::Weights played_weights(const Model::Weights& start)
{
    Model::Weights weights = start;
    weights.second_bias.fill(OUTPUT_BIAS);
    return weights;
}

Result train_model(const Model::Recipe& recipe, std::uint32_t tile_length, std::span<const std::uint8_t> decoded,
                   std::span<const std::uint8_t> source, const Model::TrainingPlan& schedule, WeightsTrained on_trained) noexcept
{
    if (refuses().load() == Refuses::TRAINING) return played_refusal();   // refused while the test has the device refuse it
    const std::lock_guard lock(device().mutex);
    ++device().trainings;
    // The schedule the CPU trainer makes, at the device's tiles a step, and the training tiles as their RGB8 (TissueWeighted_47.7):
    // whole tiles, as many decoded as source, and no float tensors in the schedule.
    const std::size_t steps = recipe.steps, bytes = decoded.size();
    const Model::Weights start = Model::initial_weights(recipe.seed);
    device().is_plan_whole = recipe.tiles == DEVICE_TILES_PER_STEP && schedule.step_tiles.size() == steps * recipe.tiles &&
                             schedule.adam.size() == steps && bytes > 0 && bytes % Model::tile_bytes(tile_length) == 0 && source.size() == bytes &&
                             schedule.decoded.empty() && schedule.source.empty() && schedule.loss_scale > 0.F &&
                             schedule.start.first == start.first && schedule.start.second == start.second;
    device().threads.emplace_back([&schedule, on_trained = std::move(on_trained)] { on_trained(Iris::Result::success(), played_weights(schedule.start)); });
    return Iris::Result::success();
}

// RTM Encode_34: the played device's tiles. It holds none unless a test asks (played_tiles().holds), so the encoder
// keeps its tiles on the CPU, as a device without AV1 encode refuses them; asked, it holds them in host memory and does
// each step with Iris-Slide's own CPU code, every completion from a thread of its own, as a GPU's would.
Result device_tiles(std::uint32_t /*tile_length*/, DeviceTiles& tiles) noexcept
{
    if (!played_tiles().holds) return Iris::Result::failure(Iris::Domain::IRIS_SLIDE, IrisSlide::SlideError::ENCODER_FAILED, "the played device holds no tiles");
    tiles = DeviceTiles {.write_frames = played_write_frames, .reduce = played_reduce, .encode = played_encode, .release = played_release,
                         .frames_max = PLAYED_FRAMES_MAX, .slots_max = PLAYED_SLOTS_MAX};
    return Iris::Result::success();
}
} // namespace IrisSlide::device_hooks

TEST_CASE("Where a parent build defines the device hook, the reference model runs on its device, in its batches of the contract's tensors", "[Encode_29]")
{
    STATIC_REQUIRE(IrisSlide::is_device_hooks_built());
    encoder_test::ScratchFolder folder;
    IrisSlide::Encoder encoder;
    const IrisSlide::EncoderDesc desc {.source = folder.path / "tissue.dcm", .destination = folder.path, .encoding = IrisSlide::TILE_ENCODING_AV1,
                                       .quality = 80, .subsampling = IrisSlide::SUBSAMPLE_420, .concurrency = 4};
    const IrisSlide::EncoderCipher cipher {.samples = 8};   // the reference model, its default precision
    const Iris::Result created = IrisSlide::create_encoder(desc, cipher, std::make_unique<TissueSource>(IrisSlide::LayerSize {.width = 6 * TILE, .height = 4 * TILE}), encoder);
    INFO(created.message);
    REQUIRE(created.succeeded());
    REQUIRE(IrisSlide::dispatch_encoder(encoder).succeeded());
    const IrisSlide::EncoderProgress progress = encoder_test::wait_for(encoder);
    INFO(progress.error);
    REQUIRE(progress.state == IrisSlide::EncoderState::DONE);
    {
        const std::lock_guard lock(device().mutex);
        REQUIRE(device().models.size() == 1);   // the slide's one model, made on the device once
        CHECK(device().models.front() > 0);
        CHECK(device().lengths == std::vector<std::uint32_t> {TILE});
        // 8 samples in one batch, then 24 finest tiles in three: every call the device's batch, [8, 48, 64, 64].
        CHECK(device().calls == std::vector<std::uint32_t>(4, DEVICE_BATCH));
        CHECK(device().is_batch_sized);
    }
    const encoder_test::LogLines lines = encoder_test::read_log(folder.path / "tissue.av1.log");
    CHECK(encoder_test::value_of(lines, "trainer") == "device");
    CHECK(encoder_test::value_of(lines, "inference") == "device");
    CHECK(encoder_test::value_of(lines, "model_precision") == "fp16");   // every slide's default (decided 2026-12-14)
    // The device's corrections, none at all, are the ones the encoder used: the model leaves every tile as decoded, as the
    // log's tissue-weighted PSNR says too (every sample trains, so none is held out to score).
    CHECK(encoder_test::value_of(lines, "network_psnr_db") == encoder_test::value_of(lines, "decoded_psnr_db"));
    CHECK(encoder_test::value_of(lines, "network_tissue_psnr_db") == encoder_test::value_of(lines, "decoded_tissue_psnr_db"));
}

TEST_CASE("Where a parent build defines the device hooks, the reference model trains on its device to the CPU trainer's plan, and the slide carries its weights", "[Encode_29]")
{
    encoder_test::ScratchFolder folder;
    IrisSlide::Encoder encoder;
    const IrisSlide::EncoderDesc desc {.source = folder.path / "tissue.dcm", .destination = folder.path, .encoding = IrisSlide::TILE_ENCODING_AV1,
                                       .quality = 80, .subsampling = IrisSlide::SUBSAMPLE_420, .concurrency = 4};
    // fp16, so the slide's graph is the device's weights folded, with no calibration between.
    const IrisSlide::EncoderCipher cipher {.precision = IrisSlide::ModelPrecision::MODEL_FP16, .samples = 8};
    std::uint32_t trainings_before = 0;
    {
        const std::lock_guard lock(device().mutex);
        trainings_before = device().trainings;
    }
    const Iris::Result created = IrisSlide::create_encoder(desc, cipher, std::make_unique<TissueSource>(IrisSlide::LayerSize {.width = 6 * TILE, .height = 4 * TILE}), encoder);
    INFO(created.message);
    REQUIRE(created.succeeded());
    REQUIRE(IrisSlide::dispatch_encoder(encoder).succeeded());
    const IrisSlide::EncoderProgress progress = encoder_test::wait_for(encoder);
    INFO(progress.error);
    REQUIRE(progress.state == IrisSlide::EncoderState::DONE);
    namespace M = IrisSlide::Model;
    M::Weights expected = IrisSlide::device_hooks::played_weights(M::initial_weights(M::Recipe {}.seed));
    M::quantize(expected);   // as every trainer of the reference model ends
    const std::lock_guard lock(device().mutex);
    CHECK(device().trainings == trainings_before + 1);
    CHECK(device().is_plan_whole);
    CHECK(device().model == M::onnx_model(M::fold(expected)));
}

// RTM Encode_39 (DeviceCodebookPick_47.15): where the device's model offers the codebook's pick, the encoder hands it the
// fitted codebook once and codes every finest tile on the device beside the model. The played device picks entry 0, the
// zero correction, for every cell, so the slide's codebook stage scores as the tiles decoded, where the CPU's pick, which
// takes an entry wherever it lowers the error, would score above them.
TEST_CASE("Where the device's model offers the codebook's pick, every finest tile is coded on the device with the fitted codebook", "[Encode_39]")
{
    constexpr std::uint32_t TILES_ACROSS = 6, TILES_DOWN = 4;
    {
        const std::lock_guard lock(device().mutex);
        device().offers_pick = true;
        device().picks = 0;
        device().coded.clear();
    }
    struct Offers {
        ~Offers()
        {
            const std::lock_guard lock(device().mutex);
            device().offers_pick = false;
        }
    } const offers;
    encoder_test::ScratchFolder folder;
    IrisSlide::Encoder encoder;
    const IrisSlide::EncoderDesc desc {.source = folder.path / "tissue.dcm", .destination = folder.path, .encoding = IrisSlide::TILE_ENCODING_AV1,
                                       .quality = 80, .subsampling = IrisSlide::SUBSAMPLE_420, .concurrency = 4};
    const IrisSlide::EncoderCipher cipher {.samples = 8};   // the reference model and its codebook, at their defaults
    const Iris::Result created = IrisSlide::create_encoder(desc, cipher, std::make_unique<TissueSource>(IrisSlide::LayerSize {.width = TILES_ACROSS * TILE, .height = TILES_DOWN * TILE}), encoder);
    INFO(created.message);
    REQUIRE(created.succeeded());
    REQUIRE(IrisSlide::dispatch_encoder(encoder).succeeded());
    const IrisSlide::EncoderProgress progress = encoder_test::wait_for(encoder);
    INFO(progress.error);
    REQUIRE(progress.state == IrisSlide::EncoderState::DONE);
    {
        const std::lock_guard lock(device().mutex);
        CHECK(device().picks == 1);
        CHECK(device().pick_entries == cipher.codebook_entries);
        CHECK(device().is_pick_whole);
        std::uint32_t coded = 0;
        for (const std::uint32_t tiles : device().coded) coded += tiles;
        CHECK(coded == TILES_ACROSS * TILES_DOWN);
        CHECK(device().is_code_batch_whole);
    }
    const encoder_test::LogLines lines = encoder_test::read_log(folder.path / "tissue.av1.log");
    CHECK(encoder_test::value_of(lines, "codebook_entries") == std::to_string(cipher.codebook_entries));
    CHECK(encoder_test::value_of(lines, "codebook_psnr_db") == encoder_test::value_of(lines, "decoded_psnr_db"));
    CHECK(encoder_test::value_of(lines, "codebook_tissue_psnr_db") == encoder_test::value_of(lines, "decoded_tissue_psnr_db"));
}

// RTM Encode_35 (EncodeTiers_47.11): the parent's tier where its hooks are built. A tier that does not apply is refused
// by name; one that cannot start is passed over, the reason in the encode's log.
TEST_CASE("Where a parent build's hooks are built, its tier is refused for JPEG tiles, a Z-stack or a source not stored as frames", "[Encode_35]")
{
    encoder_test::ScratchFolder folder;
    IrisSlide::Encoder encoder;
    const IrisSlide::LayerSize size {.width = 6 * TILE, .height = 4 * TILE};
    IrisSlide::EncoderDesc desc {.source = folder.path / "tissue.dcm", .destination = folder.path, .encoding = IrisSlide::TILE_ENCODING_JPEG,
                                 .quality = 80, .concurrency = 4, .tier = IrisSlide::EncodeTier::PARENT};
    const Iris::Result jpeg = IrisSlide::create_encoder(desc, {.samples = 8}, std::make_unique<TissueSource>(size, TissueSource::Stored {.frame_side = TILE}), encoder);
    CHECK(jpeg.message.find("the parent tier is refused for TILE_ENCODING_JPEG tiles") != std::string::npos);
    desc.encoding = IrisSlide::TILE_ENCODING_AV1;
    desc.subsampling = IrisSlide::SUBSAMPLE_420;
    const Iris::Result stack = IrisSlide::create_encoder(desc, {.samples = 8}, std::make_unique<TissueSource>(size, TissueSource::Stored {.frame_side = TILE, .planes = 3}), encoder);
    CHECK(stack.message.find("the parent tier is refused for a Z-stack of 3 focal planes") != std::string::npos);
    const Iris::Result unframed = IrisSlide::create_encoder(desc, {.samples = 8}, std::make_unique<TissueSource>(size), encoder);
    CHECK(unframed.message.find("the parent tier is refused: the source is not stored as frames") != std::string::npos);
    CHECK_FALSE(encoder);
}

TEST_CASE("Where the parent's device does not start, the encode takes the next tier and its log says why", "[Encode_35]")
{
    for (const IrisSlide::EncodeTier tier : {IrisSlide::EncodeTier::FIRST_THAT_STARTS, IrisSlide::EncodeTier::PARENT}) {
        encoder_test::ScratchFolder folder;
        IrisSlide::Encoder encoder;
        const IrisSlide::EncoderDesc desc {.source = folder.path / "tissue.dcm", .destination = folder.path, .encoding = IrisSlide::TILE_ENCODING_AV1,
                                           .quality = 80, .subsampling = IrisSlide::SUBSAMPLE_420, .concurrency = 4, .tier = tier};
        const Iris::Result created = IrisSlide::create_encoder(desc, {.model = IrisSlide::EncoderModel::MODEL_NONE},
            std::make_unique<TissueSource>(IrisSlide::LayerSize {.width = 6 * TILE, .height = 4 * TILE}, TissueSource::Stored {.frame_side = TILE}), encoder);
        INFO(created.message);
        REQUIRE(created.succeeded());
        REQUIRE(IrisSlide::dispatch_encoder(encoder).succeeded());
        const IrisSlide::EncoderProgress progress = encoder_test::wait_for(encoder);
        INFO(progress.error);
        REQUIRE(progress.state == IrisSlide::EncoderState::DONE);
        const encoder_test::LogLines lines = encoder_test::read_log(folder.path / "tissue.av1.log");
        // At first, the next tier is Vulkan video where this build carries it and it starts (ARCHITECTURE D49), else the
        // CPU's, the log naming each tier passed over in order; the parent's tier asked for falls to the CPU's alone.
        std::string next = "cpu", passed_over = "parent: the played device holds no tiles";
#if IRIS_SLIDE_VIDEO_EXT
        if (tier == IrisSlide::EncodeTier::FIRST_THAT_STARTS) {
            try {
                const IrisSlide::VideoExt::Device device;
                next = "vulkan";
            } catch (const IrisSlide::VideoExt::VideoUnavailable& refusal) {
                passed_over += std::string("; vulkan: ") + refusal.what();
            }
        }
#endif
        CHECK(encoder_test::value_of(lines, "tier") == next);
        CHECK(encoder_test::value_of(lines, "tier_fallback") == passed_over);
    }
}

// RTM Encode_34: the encoder's tiles through the device hooks, end to end, on a device this test plays: the source's
// frames written into its base tiles in pieces (frames of 200 pixels, so a frame's pieces fall in up to four tiles and a tile takes
// pieces of up to nine frames), each tile above the base reduced from its window of slots, every tile encoded from its
// slot and every slot let go. The played device does each step with Iris-Slide's own CPU code, so the slide's base
// tiles decode close to the source, which a piece written to the wrong place or a window read in the wrong order
// would not.
TEST_CASE("Where the parent's device holds the tiles, the encode writes, reduces and encodes them there and lets every slot go", "[Encode_34]")
{
    constexpr std::uint32_t FRAME_SIDE = 200;
    constexpr std::uint32_t TILES_ACROSS = 6, TILES_DOWN = 4;
    constexpr std::uint32_t BASE_TILES = TILES_ACROSS * TILES_DOWN;
    constexpr std::uint32_t TILES_ABOVE = 3 * 2 + 2 * 1 + 1;   // the layers 768 x 512, 384 x 256 and 192 x 128 at step 2
    constexpr std::uint32_t FRAMES = 8 * 6;                     // 1536 x 1024 in frames of 200: 8 across, 6 down
    constexpr double        PSNR_FLOOR_DB = 30.0;
    PlayedTiles& tiles = played_tiles();
    {
        const std::lock_guard lock(tiles.mutex);
        tiles.slots.clear();
        tiles.slot_of_key.clear();
        tiles.frames_written = tiles.frames_declined = tiles.reductions = tiles.encodes = tiles.releases = 0;
    }
    tiles.holds = true;
    struct Holds {
        ~Holds() { played_tiles().holds = false; }
    } const holds;
    encoder_test::ScratchFolder folder;
    IrisSlide::Encoder encoder;
    const IrisSlide::LayerSize size {.width = TILES_ACROSS * TILE, .height = TILES_DOWN * TILE};
    const IrisSlide::EncoderDesc desc {.source = folder.path / "tissue.dcm", .destination = folder.path, .encoding = IrisSlide::TILE_ENCODING_AV1,
                                       .quality = 80, .subsampling = IrisSlide::SUBSAMPLE_420, .concurrency = 4,
                                       .tier = IrisSlide::EncodeTier::PARENT};
    const Iris::Result created = IrisSlide::create_encoder(desc, {.model = IrisSlide::EncoderModel::MODEL_NONE},
                                                           std::make_unique<TissueSource>(size, TissueSource::Stored {.frame_side = FRAME_SIDE}), encoder);
    INFO(created.message);
    REQUIRE(created.succeeded());
    REQUIRE(IrisSlide::dispatch_encoder(encoder).succeeded());
    const IrisSlide::EncoderProgress progress = encoder_test::wait_for(encoder);
    INFO(progress.error);
    REQUIRE(progress.state == IrisSlide::EncoderState::DONE);
    const encoder_test::LogLines lines = encoder_test::read_log(folder.path / "tissue.av1.log");
    CHECK(encoder_test::value_of(lines, "tier") == "parent");
    {
        const std::lock_guard lock(tiles.mutex);
        CHECK(tiles.frames_written == FRAMES);
        CHECK(tiles.reductions == TILES_ABOVE);
        CHECK(tiles.encodes == BASE_TILES + TILES_ABOVE);
        CHECK(tiles.releases == BASE_TILES + TILES_ABOVE);
        CHECK(tiles.live() == 0);
    }
    // Each base tile as the slide decodes it against the source's own tile.
    const IrisSlide::Slide slide = IrisSlide::open_slide({.filePath = (folder.path / "tissue.av1.iris").string()});
    REQUIRE(slide);
    IrisSlide::SlideInfo info;
    REQUIRE(IrisSlide::get_slide_info(slide, info).succeeded());
    const auto base_layer = std::uint32_t(info.extent.layers.size() - 1);
    REQUIRE(info.extent.layers[base_layer].xTiles == TILES_ACROSS);
    TissueSource source(size);
    std::vector<std::uint8_t> expected(IrisSlide::TILE_BYTES);
    double worst = std::numeric_limits<double>::infinity();
    for (std::uint32_t row = 0; row < TILES_DOWN; ++row)
        for (std::uint32_t column = 0; column < TILES_ACROSS; ++column) {
            source.read_tile(column, row, expected);
            const auto decoded = IrisSlide::read_slide_tile({.slide = slide, .layerIndex = base_layer, .tileIndex = row * TILES_ACROSS + column,
                                                             .desiredFormat = Iris::FORMAT_R8G8B8A8});
            REQUIRE(decoded);
            const auto* got = static_cast<const std::uint8_t*>(decoded->data());
            const double squared = squared_error_rgb(expected, std::span(got, expected.size()));
            worst = std::min(worst, IrisSlide::Fidelity::psnr({.squared_error = squared, .values = expected.size() / IrisSlide::RGBA_BYTES * IrisSlide::RGB_BYTES}));
        }
    INFO("the worst base tile: " << worst << " dB");
    CHECK(worst >= PSNR_FLOOR_DB);
}

namespace {
/// An encode of a 6 x 4 tile slide stored as frames of one tile, on the parent's tier where @p holds has the played
/// device hold the tiles, while the device refuses @p refused (refuses()); its progress at the end, and its log where it
/// finished.
struct RefusedEncode {
    IrisSlide::EncoderProgress progress;
    encoder_test::LogLines     lines;
};
RefusedEncode encode_refusing(Refuses refused, bool holds, const IrisSlide::EncoderCipher& cipher)
{
    PlayedTiles& tiles = played_tiles();
    {
        const std::lock_guard lock(tiles.mutex);
        tiles.slots.clear();
        tiles.slot_of_key.clear();
        tiles.frames_written = tiles.frames_declined = tiles.reductions = tiles.encodes = tiles.releases = 0;
    }
    tiles.holds = holds;
    refuses() = refused;
    struct Played {
        ~Played()
        {
            played_tiles().holds = false;
            refuses() = Refuses::NONE;
        }
    } const played;
    encoder_test::ScratchFolder folder;
    IrisSlide::Encoder encoder;
    const IrisSlide::EncoderDesc desc {.source = folder.path / "tissue.dcm", .destination = folder.path, .encoding = IrisSlide::TILE_ENCODING_AV1,
                                       .quality = 80, .subsampling = IrisSlide::SUBSAMPLE_420, .concurrency = 4,
                                       .tier = holds ? IrisSlide::EncodeTier::PARENT : IrisSlide::EncodeTier::FIRST_THAT_STARTS};
    const Iris::Result created = IrisSlide::create_encoder(desc, cipher,
        std::make_unique<TissueSource>(IrisSlide::LayerSize {.width = 6 * TILE, .height = 4 * TILE}, TissueSource::Stored {.frame_side = TILE}), encoder);
    INFO(created.message);
    REQUIRE(created.succeeded());
    REQUIRE(IrisSlide::dispatch_encoder(encoder).succeeded());
    RefusedEncode ended {.progress = encoder_test::wait_for(encoder)};
    if (ended.progress.state == IrisSlide::EncoderState::DONE) ended.lines = encoder_test::read_log(folder.path / "tissue.av1.log");
    return ended;
}
} // namespace

// RTM Encode_34 (DeviceHooksResult_45.39): each call into the device's tiles is an API boundary, refusing by its Result
// and calling no completion then, so the encoder ends the encode on the Result alone, naming the device's reason. A
// tile's encode that completes as failed fails the encode though the device named nothing.
TEST_CASE("Where the parent's device refuses its tiles' work, the encode fails naming the device's reason", "[Encode_34]")
{
    const IrisSlide::EncoderCipher no_model {.model = IrisSlide::EncoderModel::MODEL_NONE};
    const IrisSlide::EncoderCipher reference {.samples = 8};   // the reference model, trained on the played device
    const std::string refused(PLAYED_REFUSED);
    struct Case {
        std::string_view           name;
        Refuses                    refused;
        IrisSlide::EncoderCipher   cipher;
        std::string                error;   // what the encode's error must hold
    };
    const std::array cases {
        Case {"a frame's write", Refuses::WRITE_FRAMES, no_model, "did not reach the device's tiles: the device's tiles refused them: " + refused},
        Case {"a sample's write", Refuses::WRITE_FRAMES, reference, "a sample for the slide's model was refused by the device's tiles: " + refused},
        Case {"a reduction", Refuses::REDUCE, no_model, "was refused by the device's reduction: " + refused},
        Case {"a tile's encode", Refuses::ENCODE, no_model, "the device's tiles refused its encode: " + refused},
        Case {"a tile's encode failed with no message", Refuses::ENCODE_FAILS_UNNAMED, no_model, "the device's tile encode failed"},
    };
    for (const Case& refusal : cases) {
        DYNAMIC_SECTION(refusal.name)
        {
            const RefusedEncode ended = encode_refusing(refusal.refused, true, refusal.cipher);
            REQUIRE(ended.progress.state == IrisSlide::EncoderState::FAILED);
            CHECK_THAT(ended.progress.error, Catch::Matchers::ContainsSubstring(refusal.error));
        }
    }
}

// RTM Encode_29, Encode_39 (DeviceHooksResult_45.39): a refusal of the slide's model, its training or its codebook's pick
// is returned naming why and calls no completion, so the encoder takes the next path for that stage and the log names the
// device's reason: the CPU trainer, ONNX Runtime's inference where this build carries it, the CPU's pick.
TEST_CASE("Where the parent's device refuses the slide's model, its training or its pick, the encode takes the next path and its log says why", "[Encode_29][Encode_39]")
{
    const std::string refused(PLAYED_REFUSED);
    struct Case {
        std::string_view name;
        Refuses          refused;
        std::string      fallback;   // what the log's model_fallback must hold
    };
    const std::array cases {
        Case {"its training", Refuses::TRAINING, "training on the CPU: " + refused},
        Case {"its pick", Refuses::PICK, "codebook pick on the CPU: " + refused},
#if IRIS_SLIDE_ONNX_RUNTIME
        Case {"its model", Refuses::MODEL, "inference on ONNX Runtime: " + refused},
#endif
    };
    {
        const std::lock_guard lock(device().mutex);
        device().offers_pick = true;
    }
    struct Offers {
        ~Offers()
        {
            const std::lock_guard lock(device().mutex);
            device().offers_pick = false;
        }
    } const offers;
    for (const Case& refusal : cases) {
        DYNAMIC_SECTION(refusal.name)
        {
            const RefusedEncode ended = encode_refusing(refusal.refused, false, {.samples = 8});
            INFO(ended.progress.error);
            REQUIRE(ended.progress.state == IrisSlide::EncoderState::DONE);
            CHECK_THAT(encoder_test::value_of(ended.lines, "model_fallback"), Catch::Matchers::ContainsSubstring(refusal.fallback));
        }
    }
#if !IRIS_SLIDE_ONNX_RUNTIME
    // With no ONNX Runtime to take the model, its refusal fails the encode, naming the device's reason.
    const RefusedEncode ended = encode_refusing(Refuses::MODEL, false, {.samples = 8});
    REQUIRE(ended.progress.state == IrisSlide::EncoderState::FAILED);
    CHECK_THAT(ended.progress.error, Catch::Matchers::ContainsSubstring(refused));
#endif
}
