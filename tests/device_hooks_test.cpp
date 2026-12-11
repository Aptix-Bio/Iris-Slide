// RTM Encode_29
// DeviceHooks_45.4 (ARCHITECTURE D42, amended 2026-12-11): the encoder as a parent build that defines the device
// hook compiles it (IRIS_SLIDE_DEVICE_HOOKS=1, tests/CMakeLists.txt). The hook is defined here as a played
// device: its trainer hands back a model whose inference takes the device's batch and completes each batch from
// a thread of its own, as a GPU's would; the test checks the encoder trains and infers the reference model
// there, with the slide's default precision, and writes the slide.
#include <algorithm>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <thread>
#include <vector>
#include <catch2/catch_test_macros.hpp>
#include "IrisCore.hpp"
#include "IrisSlideCore.hpp"
#include "IrisSlideEncoder.hpp"
#include "IrisSlideEncoderCipher.hpp"
#include "IrisSlideDeviceHooks.hpp"
#include "encoder_log.hpp"
#include "encoder_test_support.hpp"
#include "tissue_source.hpp"

namespace {
using encoder_test::STUB_ONNX;
using encoder_test::TissueSource;
constexpr std::uint32_t TILE = IrisSlide::RECUT_TILE;
/// The played device's batch: the finest tiles and the samples go to it this many a call.
constexpr std::uint32_t DEVICE_BATCH = 8;
/// The played device: the trainers called and the precision each was asked for, the tiles of each inference
/// call, and the threads its batches complete on, joined when the device goes at the program's end.
struct PlayedDevice {
    std::mutex                                 mutex;
    std::uint32_t                              trainers = 0;
    std::optional<IrisSlide::ModelPrecision>   precision;
    std::vector<std::uint32_t>                 calls;
    std::vector<std::thread>                   threads;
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

// The hook, as a parent build defines it.
namespace IrisSlide::device_hooks {
ModelTrainer reference_trainer(ModelPrecision precision)
{
    return [precision](const ModelTrainingInfo&, ModelTrained trained) {
        {
            const std::lock_guard lock(device().mutex);
            ++device().trainers;
            device().precision = precision;
        }
        TrainedModel model {.onnx = STUB_ONNX, .batch_tiles = DEVICE_BATCH};
        model.correct = [](const InferenceBatch& batch, InferenceDone done) {
            const std::lock_guard lock(device().mutex);
            device().calls.push_back(batch.tiles);
            device().threads.emplace_back([batch, done = std::move(done)] {
                std::fill(batch.corrections.begin(), batch.corrections.end(), 0.F);
                done(Iris::Result::success());
            });
        };
        trained(Iris::Result::success(), std::move(model));
    };
}
} // namespace IrisSlide::device_hooks

TEST_CASE("Where a parent build defines the device hook, the reference model trains and infers on its device, in its batches", "[Encode_29]")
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
    std::vector<std::uint32_t> calls;
    {
        const std::lock_guard lock(device().mutex);
        CHECK(device().trainers == 1);
        CHECK(device().precision == IrisSlide::ModelPrecision::MODEL_UINT8);   // a slide of one focal plane's default
        calls = device().calls;
    }
    // 8 samples in one batch, then 24 finest tiles in three: every call the device's batch.
    CHECK(calls == std::vector<std::uint32_t>(4, DEVICE_BATCH));
    const encoder_test::LogLines lines = encoder_test::read_log(folder.path / "tissue.av1.log");
    CHECK(encoder_test::value_of(lines, "trainer") == "device");
    CHECK(encoder_test::value_of(lines, "model_precision") == "uint8");
}
