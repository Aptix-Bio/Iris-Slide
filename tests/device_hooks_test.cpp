// RTM Encode_29
// DeviceHooks_45.4, DeviceInference_45.27 (ARCHITECTURE D42, amended 2026-12-11): the encoder as a parent build that
// defines the device hook compiles it (IRIS_SLIDE_DEVICE_HOOKS=1, tests/CMakeLists.txt). The hook is defined here as a
// played device: the model it makes runs the contract's tensors in the device's batch and completes each batch from a
// thread of its own, as a GPU's would, with no correction at all; the test checks the reference model, trained on the
// CPU, runs there and nowhere else, and the slide is written.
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
    CHECK(encoder_test::value_of(lines, "trainer") == "cpu");
    CHECK(encoder_test::value_of(lines, "inference") == "device");
    CHECK(encoder_test::value_of(lines, "model_precision") == "uint8");   // a slide of one focal plane's default
    // The device's corrections, none at all, are the ones the encoder used: the model leaves the held-out tiles as decoded.
    CHECK(encoder_test::value_of(lines, "held_out_network_psnr_db") == encoder_test::value_of(lines, "held_out_decoded_psnr_db"));
}
