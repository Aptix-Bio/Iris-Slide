// RTM Encode_29
// DeviceHooks_45.4, DeviceInference_45.27, DeviceTrainer_45.28 (ARCHITECTURE D42, amended 2026-12-11): the encoder as a
// parent build that defines the device hooks compiles them (IRIS_SLIDE_DEVICE_HOOKS=1, tests/CMakeLists.txt). They are
// defined here as a played device: its trainer checks the plan it is handed and completes from a thread of its own with
// the plan's starting weights, every output bias moved; the model it makes runs the contract's tensors in the device's
// batch and completes each batch from a thread of its own, as a GPU's would, with no correction at all. The tests check
// the reference model trains and runs there and nowhere else, and the slide carries the device's weights.
#include <algorithm>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <vector>
#include <catch2/catch_test_macros.hpp>
#include "IrisCore.hpp"
#include "IrisSlideCore.hpp"
#include "IrisSlideEncoder.hpp"
#include "IrisSlideEncoderCipher.hpp"
#include "IrisSlideDeviceHooks.hpp"
#include "IrisSlideCell.hpp"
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
    bool                       is_contract_sized = true;
    std::uint32_t              trainings = 0;
    bool                       is_plan_whole = true;   // every step's tiles, Adam scalars and tensors there, from the recipe's start
    std::vector<std::uint8_t>  model;                  // the last model made on the device, its graph's bytes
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
} // namespace

// The hook, as a parent build defines it: every run writes binary16 zeros, no correction at all.
namespace IrisSlide::device_hooks {
DeviceModel model_inference(std::span<const std::uint8_t> onnx, std::uint32_t tile_length)
{
    {
        const std::lock_guard lock(device().mutex);
        device().models.push_back(onnx.size());
        device().model.assign(onnx.begin(), onnx.end());
        device().lengths.push_back(tile_length);
    }
    return {.run = [](const TensorBatch& batch, InferenceDone done) {
                const std::lock_guard lock(device().mutex);
                device().calls.push_back(batch.tiles);
                const std::size_t values = std::size_t{batch.tiles} * 48 * Model::cells_of(batch.tile_length);
                device().is_contract_sized = device().is_contract_sized && batch.input.size() == values && batch.corrections.size() == values;
                device().threads.emplace_back([batch, done = std::move(done)] {
                    std::fill(batch.corrections.begin(), batch.corrections.end(), std::uint16_t {0});
                    done(Iris::Result::success());
                });
            },
            .batch_tiles = DEVICE_BATCH};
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

void train_model(const Model::Recipe& recipe, std::uint32_t tile_length, const Model::TrainingPlan& plan, WeightsTrained done)
{
    const std::lock_guard lock(device().mutex);
    ++device().trainings;
    const std::size_t steps = recipe.steps, values = plan.decoded.size();
    const Model::Weights start = Model::initial_weights(recipe.seed);
    device().is_plan_whole = plan.step_tiles.size() == steps * recipe.tiles && plan.adam.size() == steps && values > 0 &&
                             values % Model::tile_bytes(tile_length) == 0 && plan.source.size() == values && plan.loss_scale > 0.F &&
                             plan.start.first == start.first && plan.start.second == start.second;
    device().threads.emplace_back([&plan, done = std::move(done)] { done(Iris::Result::success(), played_weights(plan.start)); });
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
        CHECK(device().is_contract_sized);
    }
    const encoder_test::LogLines lines = encoder_test::read_log(folder.path / "tissue.av1.log");
    CHECK(encoder_test::value_of(lines, "trainer") == "device");
    CHECK(encoder_test::value_of(lines, "inference") == "device");
    CHECK(encoder_test::value_of(lines, "model_precision") == "uint8");   // a slide of one focal plane's default
    // The device's corrections, none at all, are the ones the encoder used: the model leaves the held-out tiles as decoded.
    CHECK(encoder_test::value_of(lines, "held_out_network_psnr_db") == encoder_test::value_of(lines, "held_out_decoded_psnr_db"));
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
