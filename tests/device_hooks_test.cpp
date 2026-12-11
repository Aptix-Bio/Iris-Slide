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

namespace {
constexpr std::uint32_t TILE = IrisSlide::RECUT_TILE;
/// The played device's batch: the finest tiles and the samples go to it this many a call.
constexpr std::uint32_t DEVICE_BATCH = 8;
/// A stub model's bytes: the slide carries them, and nothing here reads them back.
const std::vector<std::uint8_t> STUB_ONNX {0x08, 0x0A, 0x12, 0x04, 'm', 'o', 'c', 'k'};

/// A slide of tissue on its left half and glass on its right, 6 x 4 finest tiles.
class TissueSource final : public IrisSlide::Source {
public:
    IrisSlide::LayerSize size() const noexcept override { return {.width = 6 * TILE, .height = 4 * TILE}; }
    const IrisSlide::SourceMeasurements& measurements() const noexcept override { return _measurements; }
    std::uint32_t planes() const noexcept override { return 1; }
    std::uint64_t read_scratch_bytes() const noexcept override { return 0; }
    void read_tile(std::uint32_t x, std::uint32_t y, std::span<std::uint8_t> rgba) override
    {
        for (std::uint32_t row = 0; row < TILE; ++row)
            for (std::uint32_t column = 0; column < TILE; ++column) {
                const std::uint64_t gx = std::uint64_t{x} * TILE + column, gy = std::uint64_t{y} * TILE + row;
                auto* px = &rgba[(std::size_t{row} * TILE + column) * 4];
                const bool tissue = gx < 3 * TILE;
                px[0] = tissue ? static_cast<std::uint8_t>(120 + (gx * 3 + gy * 5) % 37) : 0xF4;
                px[1] = tissue ? static_cast<std::uint8_t>(60 + (gx * 7 + gy * 2) % 37) : 0xF4;
                px[2] = tissue ? static_cast<std::uint8_t>(130 + (gx * 4 + gy * 9) % 37) : 0xF6;
                px[3] = 0xFF;
            }
    }

private:
    IrisSlide::SourceMeasurements _measurements {.microns_per_pixel = 0.25, .magnification = 40.0};
};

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
    const Iris::Result created = IrisSlide::create_encoder(desc, cipher, std::make_unique<TissueSource>(), encoder);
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
