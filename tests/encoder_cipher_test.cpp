// Copyright (c) 2026 Aptix Bio
//
// RTM Encode_21, Encode_22, Encode_23
// EncoderTakesNetwork_32.5, NetworkWritten_32.6, CodebookFit_32.9,
// IndicesInline_32.10: one encode writes the finished slide with its cipher. The encoder chooses
// tissue tiles, hands them to the slide's trainer (Iris-Slide's reference model, or the caller's,
// which completes from any thread at any time), fits the codebook to the model's residual, codes
// each finest-layer tile's indices as it compresses the tile, and lays the cipher down before the
// tile table that points at it, so the slide is sealed once. The slides are made in the test: tissue
// on the left and glass on the right.
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <mutex>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include "IrisCore.hpp"
#include "IrisBuffer.hpp"
#include "IrisSlideCore.hpp"
#include "IrisSlideEncoder.hpp"
#include "IrisSlideEncoderCipher.hpp"
#include "IrisSlideGeometry.hpp"
#include "IrisSlideTiles.hpp"
#include "IrisSlideEncoderFit.hpp"
#if IRIS_SLIDE_ONNX_RUNTIME
#include "IrisSlideOnnx.hpp"
#endif
#include "IrisSlideCell.hpp"
#include "IFE_Bytes.hpp"
#include "IFE_Parser.hpp"
#include "IFE_Primitives.hpp"
#include "encoder_log.hpp"
#include "encoder_test_support.hpp"
#include "tissue_source.hpp"
#include "onnx_test_support.hpp"

using Catch::Matchers::ContainsSubstring;
using encoder_test::ScratchFolder;
using encoder_test::wait_for;
using IrisSlide::EncoderModel;
using encoder_test::stub_onnx;
using encoder_test::TissueSource;

namespace {
constexpr std::uint32_t TILE = IrisSlide::RECUT_TILE;
constexpr std::uint32_t CELLS = (TILE / 4) * (TILE / 4);

constexpr IrisSlide::LayerSize SLIDE {.width = 6 * TILE, .height = 4 * TILE};   // 6 x 4 finest tiles
/// Above this PSNR a scored plane is taken as all but lossless, as a flat plane is; tissue scores below it.
constexpr double FLAT_PLANE_PSNR_DB = 55.0;

/// A Z-stack of three planes whose middle plane, the one Iris-Slide shows, is TissueSource's slide
/// and whose outer planes are flat gray, which AV1 stores all but exactly.
class FocusedStackSource final : public IrisSlide::Source {
public:
    static constexpr std::uint32_t STACK_PLANES = 3;
    static constexpr std::uint8_t  FLAT_GRAY = 0xC0;   // the outer planes' every channel
    explicit FocusedStackSource(IrisSlide::LayerSize size) : _focused(size) {}
    IrisSlide::LayerSize size() const noexcept override { return _focused.size(); }
    const IrisSlide::SourceMeasurements& measurements() const noexcept override { return _focused.measurements(); }
    std::uint32_t planes() const noexcept override { return STACK_PLANES; }
    std::uint64_t read_scratch_bytes() const noexcept override { return 0; }
    void read_tile(std::uint32_t x, std::uint32_t y, std::span<std::uint8_t> rgba) override
    {
        constexpr std::size_t PLANE_BYTES = std::size_t{TILE} * TILE * IrisSlide::RGBA_BYTES;
        for (std::uint32_t plane = 0; plane < STACK_PLANES; ++plane) {
            const auto out = rgba.subspan(plane * PLANE_BYTES, PLANE_BYTES);
            if (plane == STACK_PLANES / 2) { _focused.read_tile(x, y, out); continue; }
            for (std::size_t at = 0; at < PLANE_BYTES; at += IrisSlide::RGBA_BYTES) {
                out[at] = out[at + 1] = out[at + 2] = FLAT_GRAY;
                out[at + 3] = 0xFF;   // opaque
            }
        }
    }
private:
    TissueSource _focused;
};

/// Starts an encode of @p source with @p cipher into @p folder, AV1 at quality 80; the encoder.
IrisSlide::Encoder start(std::unique_ptr<IrisSlide::Source> source, const std::filesystem::path& folder, const IrisSlide::EncoderCipher& cipher)
{
    IrisSlide::Encoder encoder;
    const IrisSlide::EncoderDesc desc {.source = folder / "tissue.dcm", .destination = folder, .encoding = IrisSlide::TILE_ENCODING_AV1,
                                       .quality = 80, .subsampling = IrisSlide::SUBSAMPLE_420, .concurrency = 4};
    const Iris::Result created = IrisSlide::create_encoder(desc, cipher, std::move(source), encoder);
    INFO(created.message);
    REQUIRE(created.succeeded());
    const Iris::Result dispatched = IrisSlide::dispatch_encoder(encoder);
    INFO(dispatched.message);
    REQUIRE(dispatched.succeeded());
    return encoder;
}

/// What a caller's trainer was handed, and a model of stub bytes whose inference corrects nothing:
/// the codebook is then fitted to the decode's own error.
struct Seen {
    std::uint32_t tile_length = 0;
    std::size_t   train = 0;
    bool          sample_sizes = true;
};
IrisSlide::TrainedModel stub_model()
{
    return {.onnx = stub_onnx(),
            .correct = [](const IrisSlide::InferenceBatch& batch, const IrisSlide::InferenceDone& on_inferred) noexcept {
                std::fill(batch.corrections.begin(), batch.corrections.end(), 0.0F);
                on_inferred(Iris::Result::success());
                return Iris::Result::success();
            }};
}

IrisSlide::Slide open_written(const std::filesystem::path& folder)
{
    const IrisSlide::Slide slide = IrisSlide::open_slide({.filePath = (folder / "tissue.av1.iris").string()});
    REQUIRE(slide);
    return slide;
}
} // namespace

TEST_CASE("A caller's trainer is handed the tissue samples and completes later from its own thread; the slide carries its model and codebook",
          "[Encode_21][Encode_22][Encode_23]")
{
    ScratchFolder folder;
    auto seen = std::make_shared<Seen>();
    // Joined at scope exit, as a std::jthread would be; macOS 15's libc++ has no std::jthread.
    struct JoinedThread {
        std::thread thread;
        ~JoinedThread() { if (thread.joinable()) thread.join(); }
    } trainer_thread;
    const IrisSlide::EncoderCipher cipher {
        .model = EncoderModel::MODEL_CALLER,
        .samples = 8,
        .trainer = [seen, &trainer_thread](const IrisSlide::ModelTrainingInfo& info, IrisSlide::ModelTrained trained) {
            seen->tile_length = info.tile_length;
            seen->train = info.train.size();
            for (const auto& sample : info.train)
                seen->sample_sizes = seen->sample_sizes && sample.decoded.size() == std::size_t{TILE} * TILE * 3 && sample.source.size() == sample.decoded.size();
            // As an asynchronous operation completes: later, from another thread, the initiating call
            // long returned.
            trainer_thread.thread = std::thread([trained] {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                trained(Iris::Result::success(), stub_model());
                trained(Iris::Result::success(), stub_model());   // a second call does nothing
            });
            return Iris::Result::success();
        }};
    const IrisSlide::Encoder encoder = start(std::make_unique<TissueSource>(SLIDE), folder.path, cipher);
    const IrisSlide::EncoderProgress progress = wait_for(encoder);
    INFO(progress.error);
    REQUIRE(progress.state == IrisSlide::EncoderState::DONE);
    CHECK(seen->tile_length == TILE);
    CHECK(seen->train == 8);        // 8 samples, every one trained on (decided 2026-12-13: none held out)
    CHECK(seen->sample_sizes);

    const IrisSlide::Slide slide = open_written(folder.path);
    IrisSlide::SlideInfo info;
    REQUIRE(IrisSlide::get_slide_info(slide, info).succeeded());
    const auto finest = static_cast<std::uint32_t>(info.extent.layers.size() - 1);
    IrisSlide::CipherGetInfo got;
    const Iris::Result read = IrisSlide::get_cipher({.slide = slide, .layer = finest}, got);
    INFO(read.message);
    REQUIRE(read.succeeded());
    CHECK(got.layers == IrisSlide::Cipher::Layers{.start = finest, .number = 1});
    REQUIRE(got.model.serialized);
    CHECK(std::ranges::equal(std::span(static_cast<const std::uint8_t*>(got.model.serialized->data()), got.model.serialized->size()), stub_onnx()));
    CHECK(got.codebook.entries == IrisSlide::CODEBOOK_ENTRIES_DEFAULT);
    CHECK(got.codebook.dtype == Iris::File::constants::CodebookDtypes::CODEBOOK_FP16);
    CHECK(got.tile_streams == Iris::File::constants::CipherStreams::CIPHER_STREAM_VQ_INDICES);
    // Tissue tiles carry indices, glass tiles none: the codebook pays only where the decode errs.
    std::vector<std::uint16_t> indices(CELLS);
    IrisSlide::TileIndicesInfo tile;
    REQUIRE(IrisSlide::read_tile_indices({.slide = slide, .layer = finest, .tile = 0}, indices, tile).succeeded());
    CHECK(tile.stored);
    REQUIRE(IrisSlide::read_tile_indices({.slide = slide, .layer = finest, .tile = 5}, indices, tile).succeeded());
    CHECK_FALSE(tile.stored);
}

TEST_CASE("The encoder lets go of a caller's trainer once it has called it and of the model's inference once every tile is drawn",
          "[Encode_22]")
{
    // What each callback holds is gone once the encoder lets go of the callback, while the test still
    // holds the encoder: a trainer or inference that held its own encoder would otherwise keep it
    // alive for ever (style guide, Resources: a shared object holds no callback past its use).
    ScratchFolder folder;
    auto trainer_token = std::make_shared<int>(0);
    auto inference_token = std::make_shared<int>(0);
    const std::weak_ptr<int> trainer_held = trainer_token, inference_held = inference_token;
    IrisSlide::Encoder encoder;
    {   // the test's cipher goes, so only the encoder's copy holds the trainer
        const IrisSlide::EncoderCipher cipher {
            .model = EncoderModel::MODEL_CALLER,
            .samples = 8,
            .trainer = [trainer_token, inference_token](const IrisSlide::ModelTrainingInfo&, IrisSlide::ModelTrained trained) {
                IrisSlide::TrainedModel model = stub_model();
                model.correct = [inference_token, stub = std::move(model.correct)](const IrisSlide::InferenceBatch& batch,
                                                                                IrisSlide::InferenceDone on_inferred) noexcept {
                    return stub(batch, std::move(on_inferred));
                };
                trained(Iris::Result::success(), std::move(model));
                return Iris::Result::success();
            }};
        trainer_token.reset();
        inference_token.reset();
        encoder = start(std::make_unique<TissueSource>(SLIDE), folder.path, cipher);
    }
    const IrisSlide::EncoderProgress progress = wait_for(encoder);
    INFO(progress.error);
    REQUIRE(progress.state == IrisSlide::EncoderState::DONE);
    CHECK(trainer_held.expired());
    CHECK(inference_held.expired());
}

/// Whether @p held expires within RELEASE_WAIT: what a task lets go of goes once that task returns.
constexpr std::chrono::seconds RELEASE_WAIT {10};
bool expires_within(const std::weak_ptr<const void>& held)
{
    const auto deadline = std::chrono::steady_clock::now() + RELEASE_WAIT;
    while (!held.expired() && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(encoder_test::POLL);
    return held.expired();
}

/// A model whose inference holds @p token and fails the encode, once @p go is set.
IrisSlide::TrainedModel failing_model(std::shared_ptr<int> token, std::shared_ptr<std::atomic<bool>> go)
{
    return {.onnx = stub_onnx(),
            .correct = [token = std::move(token), go = std::move(go)](const IrisSlide::InferenceBatch&, const IrisSlide::InferenceDone& on_inferred) noexcept {
                while (!go->load()) std::this_thread::sleep_for(encoder_test::POLL);
                on_inferred(Iris::Result::failure(Iris::Domain::IRIS_SLIDE, IrisSlide::SlideError::ENCODER_FAILED, "the inference failed"));
                return Iris::Result::success();
            }};
}

TEST_CASE("A failed encode lets go of the caller's inference once its last task calling it returns", "[Encode_22]")
{
    // The encoder lets go of the inference once no task is calling it, while the test still holds the
    // encoder: an inference that held its own encoder would otherwise keep it alive for ever.
    ScratchFolder folder;
    auto token = std::make_shared<int>(0);
    const std::weak_ptr<int> held = token;
    const auto go = std::make_shared<std::atomic<bool>>(true);
    IrisSlide::Encoder encoder;
    {
        const IrisSlide::EncoderCipher cipher {
            .model = EncoderModel::MODEL_CALLER,
            .samples = 8,
            .trainer = [token, go](const IrisSlide::ModelTrainingInfo&, IrisSlide::ModelTrained trained) {
                trained(Iris::Result::success(), failing_model(token, go));
                return Iris::Result::success();
            }};
        token.reset();
        encoder = start(std::make_unique<TissueSource>(SLIDE), folder.path, cipher);
    }
    const IrisSlide::EncoderProgress progress = wait_for(encoder);
    REQUIRE(progress.state == IrisSlide::EncoderState::FAILED);
    CHECK_THAT(progress.error, ContainsSubstring("the inference failed"));
    CHECK(expires_within(held));
}

TEST_CASE("A tall slide encoded with its cipher reaches DONE while its finest tiles wait to be scored", "[Encode_11][Encode_22]")
{
    // FreedOnReduce_45.29: the tiles above the base are made inline by the worker that completes their window, so the
    // step that writes the last base row in flight must start the next one itself; before, the step started base
    // rows before it wrote. The model's inference takes 32 finest tiles a batch, about 11 rows of this slide 3 tiles
    // wide, so the tiles held for its batch pass the slide's working set while the batch waits for rows not yet
    // started: with no row in flight and nothing left to call advance(), that encode stopped.
    constexpr auto DEADLINE = std::chrono::seconds(60);
    constexpr std::uint32_t WIDE_BATCH = 32;
    ScratchFolder folder;
    const IrisSlide::EncoderCipher cipher {
        .model = EncoderModel::MODEL_CALLER, .samples = 4,
        .trainer = [](const IrisSlide::ModelTrainingInfo&, IrisSlide::ModelTrained trained) {
            IrisSlide::TrainedModel model = stub_model();
            model.batch_tiles = WIDE_BATCH;
            trained(Iris::Result::success(), std::move(model));
            return Iris::Result::success();
        }};
    IrisSlide::Encoder encoder;
    const IrisSlide::EncoderDesc desc {.source = folder.path / "tissue.dcm", .destination = folder.path, .encoding = IrisSlide::TILE_ENCODING_JPEG,
                                       .concurrency = 4};
    const Iris::Result created = IrisSlide::create_encoder(desc, cipher, std::make_unique<TissueSource>(IrisSlide::LayerSize {.width = 3 * TILE, .height = 24 * TILE}),
                                                           encoder);
    INFO(created.message);
    REQUIRE(created.succeeded());
    REQUIRE(IrisSlide::dispatch_encoder(encoder).succeeded());
    IrisSlide::EncoderProgress progress;
    const auto deadline = std::chrono::steady_clock::now() + DEADLINE;
    do {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        REQUIRE(IrisSlide::encoder_progress(encoder, progress).succeeded());
    } while (progress.state == IrisSlide::EncoderState::ACTIVE && std::chrono::steady_clock::now() < deadline);
    INFO(progress.error);
    if (progress.state == IrisSlide::EncoderState::ACTIVE) REQUIRE(IrisSlide::interrupt_encoder(encoder).succeeded());
    CHECK(progress.state == IrisSlide::EncoderState::DONE);
}

TEST_CASE("Every shape of slide, layer step, worker count and inference batch encodes to DONE, none of them stalling", "[Encode_11][Encode_22]")
{
    // FreedOnReduce_45.29: the pyramid is made tile by tile, each tile above the base by the worker that completes its
    // window, and base rows are admitted against the slide's working set; a stall anywhere in that leaves an encode
    // ACTIVE with every worker idle. Each combination below must reach DONE within its deadline, or the test names
    // it: slides one tile, one row, one column, narrow and tall, and wider than the workers; layer steps 2 and 4;
    // 1, 3 and 8 workers; no cipher, and a cipher whose inference takes 1 or 32 tiles a batch (32 holding the
    // finest tiles of many rows for one batch).
    constexpr auto DEADLINE = std::chrono::seconds(20);
    struct Shape {
        std::uint32_t across, down;
    };
    static constexpr std::array<Shape, 5> SHAPES {{{1, 1}, {1, 9}, {9, 1}, {3, 24}, {11, 7}}};
    // Each combination a run of its own (Catch2's generators): the shape, the layer step, the workers and the batch,
    // 0 for no cipher.
    const Shape shape = SHAPES[GENERATE(Catch::Generators::range<std::size_t>(0, SHAPES.size()))];
    const std::uint32_t layer_step = GENERATE(2U, 4U);
    const std::uint32_t workers = GENERATE(1U, 3U, 8U);
    const std::uint32_t batch = GENERATE(0U, 1U, 32U);
    INFO(shape.across << " x " << shape.down << " tiles, layer step " << layer_step << ", " << workers << " workers, "
                      << (batch == 0 ? std::string("no cipher") : "a cipher of batch " + std::to_string(batch)));
    ScratchFolder folder;
    IrisSlide::EncoderCipher cipher {.model = EncoderModel::MODEL_NONE};
    if (batch != 0)
        cipher = {.model = EncoderModel::MODEL_CALLER, .samples = 4,
                  .trainer = [batch](const IrisSlide::ModelTrainingInfo&, IrisSlide::ModelTrained trained) {
                      IrisSlide::TrainedModel model = stub_model();
                      model.batch_tiles = batch;
                      trained(Iris::Result::success(), std::move(model));
                      return Iris::Result::success();
                  }};
    IrisSlide::Encoder encoder;
    const IrisSlide::EncoderDesc desc {.source = folder.path / "tissue.dcm", .destination = folder.path,
                                       .encoding = IrisSlide::TILE_ENCODING_JPEG, .concurrency = workers, .layer_step = layer_step};
    const IrisSlide::LayerSize size {.width = shape.across * TILE, .height = shape.down * TILE};
    const Iris::Result created = IrisSlide::create_encoder(desc, cipher, std::make_unique<TissueSource>(size), encoder);
    INFO(created.message);
    REQUIRE(created.succeeded());
    REQUIRE(IrisSlide::dispatch_encoder(encoder).succeeded());
    IrisSlide::EncoderProgress progress;
    const auto deadline = std::chrono::steady_clock::now() + DEADLINE;
    do {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        REQUIRE(IrisSlide::encoder_progress(encoder, progress).succeeded());
    } while (progress.state == IrisSlide::EncoderState::ACTIVE && std::chrono::steady_clock::now() < deadline);
    INFO(progress.error);
    if (progress.state == IrisSlide::EncoderState::ACTIVE) REQUIRE(IrisSlide::interrupt_encoder(encoder).succeeded());
    REQUIRE(progress.state == IrisSlide::EncoderState::DONE);
}

TEST_CASE("A model's run takes each batch as the contract's binary16 tensors, B x 48 x cells x cells, and gives its corrections back, completing once",
          "[Encode_29]")
{
    // DeviceInference_45.27: ONNX Runtime's run and a device's take the same tensors, packed and unpacked here. The
    // expected layout is computed from the contract's definition, value (r * 4 + c) * 3 + ch of the cell holding pixel
    // (r, c) at channel (r * 4 + c) * 3 + ch, then the cell's row and column.
    constexpr std::uint32_t LENGTH = 8, TILES = 3, CELLS = LENGTH / 4;
    constexpr std::size_t BYTES = std::size_t{LENGTH} * LENGTH * 3, VALUES = TILES * BYTES;
    const auto at_in_tensor = [](std::size_t tile, std::size_t y, std::size_t x, std::size_t ch) {
        return tile * BYTES + (((y % 4) * 4 + x % 4) * 3 + ch) * CELLS * CELLS + (y / 4) * CELLS + x / 4;
    };
    std::vector<std::uint8_t> decoded(VALUES);
    for (std::size_t at = 0; at < VALUES; ++at) decoded[at] = static_cast<std::uint8_t>((at * 37 + 11) % 256);
    std::vector<std::uint16_t> seen;
    std::vector<std::thread> threads;
    const IrisSlide::ModelInference inference = IrisSlide::tensor_inference(
        [&seen, &threads](const IrisSlide::TensorBatch& batch, IrisSlide::InferenceDone on_inferred) {
            seen.assign(batch.input.begin(), batch.input.end());
            CHECK(batch.tiles == TILES);
            // Completed from a thread of its own after the call returns, as a device's run is.
            threads.emplace_back([batch, on_inferred = std::move(on_inferred)] {
                for (std::size_t at = 0; at < batch.corrections.size(); ++at)
                    batch.corrections[at] = Iris::File::float_to_half(static_cast<float>(at % 97) / 1024.F);
                on_inferred(Iris::Result::success());
            });
            return Iris::Result::success();
        },
        LENGTH);
    std::vector<float> corrections(VALUES, -1.F);
    std::atomic<int> completions = 0;
    std::string message;
    const Iris::Result handed =
        inference({.tile_length = LENGTH, .tiles = TILES, .decoded = decoded, .corrections = corrections}, [&message, &completions](const Iris::Result& result) {
            message = result.message;
            CHECK(result.succeeded());
            ++completions;
        });
    for (std::thread& thread : threads) thread.join();
    INFO(handed.message);
    REQUIRE(handed.succeeded());
    INFO(message);
    REQUIRE(completions == 1);
    REQUIRE(seen.size() == VALUES);
    std::size_t wrong_in = 0, wrong_out = 0;
    for (std::size_t tile = 0; tile < TILES; ++tile)
        for (std::size_t y = 0; y < LENGTH; ++y)
            for (std::size_t x = 0; x < LENGTH; ++x)
                for (std::size_t ch = 0; ch < 3; ++ch) {
                    const std::size_t pixel = tile * BYTES + (y * LENGTH + x) * 3 + ch, place = at_in_tensor(tile, y, x, ch);
                    wrong_in += seen[place] != Iris::File::float_to_half(static_cast<float>(decoded[pixel]) / 255.F);
                    wrong_out += corrections[pixel] != static_cast<float>(place % 97) / 1024.F;
                }
    CHECK(wrong_in == 0);
    CHECK(wrong_out == 0);

    // A batch refused, the batch's or the run's refusal returned with ENCODER_FAILED naming it and no completion called;
    // or a batch the run takes and fails, its completion called once with ENCODER_FAILED naming why (DeviceHooksResult_45.39).
    struct Outcome {
        Iris::Result handed = Iris::Result::success();
        int          calls = 0;
        Iris::Result last = Iris::Result::success();
    };
    const auto run_one = [&decoded](const IrisSlide::TensorInference& run, std::uint32_t tile_length, std::uint32_t tiles) {
        std::vector<float> out(std::size_t{tiles} * IrisSlide::Model::tile_bytes(tile_length));
        Outcome outcome;
        outcome.handed = IrisSlide::tensor_inference(run, LENGTH)({.tile_length = tile_length, .tiles = tiles,
                                                                   .decoded = std::span(decoded).first(out.size()), .corrections = out},
                                                                  [&outcome](Iris::Result result) {
                                                                      ++outcome.calls;
                                                                      outcome.last = std::move(result);
                                                                  });
        return outcome;
    };
    const auto refuses = [&run_one](const IrisSlide::TensorInference& run, std::uint32_t tile_length, const std::string& names) {
        const Outcome outcome = run_one(run, tile_length, 1);
        INFO(names);
        CHECK(outcome.calls == 0);
        CHECK(outcome.handed.failed());
        CHECK_THAT(outcome.handed.message, ContainsSubstring(names));
    };
    const auto fails = [&run_one](const IrisSlide::TensorInference& run, const std::string& names) {
        const Outcome outcome = run_one(run, LENGTH, 1);
        INFO(names);
        CHECK(outcome.handed.succeeded());
        CHECK(outcome.calls == 1);
        CHECK(outcome.last.failed());
        CHECK_THAT(outcome.last.message, ContainsSubstring(names));
    };
    const auto writes_nan = [](const IrisSlide::TensorBatch& batch, const IrisSlide::InferenceDone& on_inferred) {
        std::fill(batch.corrections.begin(), batch.corrections.end(), std::uint16_t {0x7E00});   // binary16's quiet NaN
        on_inferred(Iris::Result::success());
        return Iris::Result::success();
    };
    fails(writes_nan, "not finite");
    fails([](const IrisSlide::TensorBatch&, const IrisSlide::InferenceDone& on_inferred) {
        on_inferred(Iris::Result::failure(Iris::Domain::IRIS_SLIDE, IrisSlide::SlideError::ENCODER_FAILED, "the run failed"));
        return Iris::Result::success();
    }, "the run failed");
    refuses([](const IrisSlide::TensorBatch&, const IrisSlide::InferenceDone&) {
        return Iris::Result::failure(Iris::Domain::IRIS_SLIDE, IrisSlide::SlideError::ENCODER_FAILED, "the device was lost");
    }, LENGTH, "the device was lost");
    refuses(writes_nan, 2 * LENGTH, "tiles of 8");
}

#if IRIS_SLIDE_ONNX_RUNTIME
TEST_CASE("A trainer's model ONNX Runtime cannot load fails the encode by name, so no slide carries it", "[Encode_24]")
{
    // ModelChecked_45.22: the encoder loads every model it would embed, any trainer's, before the slide carries it.
    ScratchFolder folder;
    constexpr std::string_view NOT_ONNX = "bytes no reader can load as a model";
    const IrisSlide::EncoderCipher cipher {
        .model = EncoderModel::MODEL_CALLER,
        .samples = 8,
        .trainer = [NOT_ONNX](const IrisSlide::ModelTrainingInfo&, IrisSlide::ModelTrained trained) {
            IrisSlide::TrainedModel model = stub_model();
            model.onnx.assign(NOT_ONNX.begin(), NOT_ONNX.end());
            trained(Iris::Result::success(), std::move(model));
            return Iris::Result::success();
        }};
    const IrisSlide::Encoder encoder = start(std::make_unique<TissueSource>(SLIDE), folder.path, cipher);
    const IrisSlide::EncoderProgress progress = wait_for(encoder);
    REQUIRE(progress.state == IrisSlide::EncoderState::FAILED);
    CHECK_THAT(progress.error, ContainsSubstring("a model ONNX Runtime refuses"));
}
#endif

TEST_CASE("An inference that holds its own encoder is let go after a failed encode, and the encoder freed with it", "[Encode_22]")
{
    // The inference holds the test's handle to its encoder, so once the test drops its own, the
    // inference holds the last one; letting the inference go then ends the encoder from one of the
    // encoder's own tasks, which hands the end to a thread outside its pool.
    ScratchFolder folder;
    const auto go = std::make_shared<std::atomic<bool>>(false);
    std::weak_ptr<IrisSlide::Encoder::element_type> encoder_held;
    {   // the slot, the token and the test's handle go with this scope: only the encoder holds them after it
        const auto slot = std::make_shared<IrisSlide::Encoder>();
        auto token = std::make_shared<int>(0);
        const IrisSlide::EncoderCipher cipher {
            .model = EncoderModel::MODEL_CALLER,
            .samples = 8,
            .trainer = [token, go, slot](const IrisSlide::ModelTrainingInfo&, IrisSlide::ModelTrained trained) {
                IrisSlide::TrainedModel model = failing_model(token, go);
                model.correct = [slot, failing = std::move(model.correct)](const IrisSlide::InferenceBatch& batch,
                                                                          IrisSlide::InferenceDone on_inferred) {
                    return failing(batch, std::move(on_inferred));
                };
                trained(Iris::Result::success(), std::move(model));
                return Iris::Result::success();
            }};
        IrisSlide::Encoder encoder = start(std::make_unique<TissueSource>(SLIDE), folder.path, cipher);
        encoder_held = encoder;
        *slot = encoder;   // the inference's handle: the cycle the release breaks
    }
    go->store(true);   // the inference fails the encode now that its handle is set
    CHECK(expires_within(encoder_held));
}

TEST_CASE("The reference model trains on the slide's tissue and is written with its codebook", "[Encode_22][Encode_23][trains_reference_model]")
{
    ScratchFolder folder;
    const IrisSlide::Encoder encoder = start(std::make_unique<TissueSource>(SLIDE), folder.path, {.samples = 8});
    const IrisSlide::EncoderProgress progress = wait_for(encoder);
    INFO(progress.error);
    REQUIRE(progress.state == IrisSlide::EncoderState::DONE);
    const IrisSlide::Slide slide = open_written(folder.path);
    IrisSlide::SlideInfo info;
    REQUIRE(IrisSlide::get_slide_info(slide, info).succeeded());
    IrisSlide::CipherGetInfo got;
    REQUIRE(IrisSlide::get_cipher({.slide = slide, .layer = static_cast<std::uint32_t>(info.extent.layers.size() - 1)}, got).succeeded());
    CHECK(got.model.contract == Iris::File::constants::ModelContracts::MODEL_CONTRACT_RGB_CORRECTIONS);
    REQUIRE(got.model.serialized);
    const auto* model = static_cast<const std::uint8_t*>(got.model.serialized->data());
    CHECK(got.codebook.entries == IrisSlide::CODEBOOK_ENTRIES_DEFAULT);
    // fp16 by default for every slide (decided 2026-12-14 by the maintainer, where a slide of one focal plane was
    // uint8): ONNX Runtime loads the unquantized graph.
    const encoder_test::LoadedModel loaded = encoder_test::loaded_model(std::span(model, got.model.serialized->size()));
    CHECK(loaded.ops == std::vector<std::string> {"Conv", "Relu", "Conv"});
}

TEST_CASE("A slide encoded with its cipher is written once: FILE_REVISION 0, the cipher laid down before the slide is sealed",
          "[Encode_22][trains_reference_model]")
{
    // IFE's FILE_REVISION counts the modifications made after a slide is written; the encoder's cipher
    // is part of the encode, so a fresh slide carries none.
    ScratchFolder folder;
    const IrisSlide::Encoder encoder = start(std::make_unique<TissueSource>(SLIDE), folder.path, {.samples = 8});
    const IrisSlide::EncoderProgress progress = wait_for(encoder);
    INFO(progress.error);
    REQUIRE(progress.state == IrisSlide::EncoderState::DONE);
    Iris::File::Parser parser;
    REQUIRE(Iris::File::create_parser({.filepath = (folder.path / "tissue.av1.iris").string()}, parser).succeeded());
    REQUIRE(parser.validate_file_structure().succeeded());
    CHECK(Iris::File::versioned_root(parser.data(), parser.size()).file_revision() == 0);
    const IrisSlide::Slide slide = open_written(folder.path);
    IrisSlide::SlideInfo info;
    REQUIRE(IrisSlide::get_slide_info(slide, info).succeeded());
    IrisSlide::CipherGetInfo got;
    CHECK(IrisSlide::get_cipher({.slide = slide, .layer = static_cast<std::uint32_t>(info.extent.layers.size() - 1)}, got).succeeded());
}

TEST_CASE("Every slide the encoder writes carries IFE's file summary after its header, its cipher run the cipher the tile table names",
          "[Encode_27][trains_reference_model]")
{
    // IFE's Builder reserves the summary right after the file header and fills it at finalize (its
    // SB-1.3), so a reader that fetches byte ranges opens the slide in two requests; the cipher run is
    // the placement append_cipher returned, which finalize must be given.
    ScratchFolder folder;
    const IrisSlide::Encoder encoder = start(std::make_unique<TissueSource>(SLIDE), folder.path, {.samples = 8});
    const IrisSlide::EncoderProgress progress = wait_for(encoder);
    INFO(progress.error);
    REQUIRE(progress.state == IrisSlide::EncoderState::DONE);
    Iris::File::Parser parser;
    REQUIRE(Iris::File::create_parser({.filepath = (folder.path / "tissue.av1.iris").string()}, parser).succeeded());
    REQUIRE(parser.validate_file_structure().succeeded());
    const auto header = Iris::File::versioned_root(parser.data(), parser.size());
    const auto summary = header.summary_offset();
    REQUIRE(summary.in_bounds());
    CHECK(summary.__offset == Iris::File::blocks::FILE_HEADER::header_size);
    CHECK(summary.tile_table_offset().__offset == header.tile_table_offset().__offset);
    CHECK(summary.metadata_offset().__offset == header.metadata_offset().__offset);
    const Iris::File::Offset cipher = header.tile_table_offset().cipher_offset().__offset;
    CHECK(cipher != Iris::File::constants::NULL_OFFSET);
    CHECK(summary.cipher_run_offset().__offset == cipher);
    CHECK(summary.cipher_run_size().value_or(0) > 0);
}

namespace {
using encoder_test::LogLines;
using encoder_test::read_log;
using encoder_test::value_of;
/// The least the reference model must lift the tissue source's tiles above their decode, in dB,
/// against the lossless source, so an encode whose model corrects nothing fails the log's check.
constexpr double MIN_MODEL_GAIN_DB = 0.25;
/// The log's scores: the lines that do not depend on time.
LogLines scores_of(const LogLines& lines)
{
    LogLines scores;
    for (const auto& line : lines)
        if (line.first.ends_with("_db") || line.first.starts_with("codebook")) scores.push_back(line);
    return scores;
}

/// A device as the test plays one: each batch its inference is handed runs on a thread of its own after a
/// pause, after the call has returned, through the model's own inference; the tiles of each call
/// are recorded. Every call after the first `free_calls` (the samples' runs, which come first) completes
/// only once `held` is cleared, so the test can see what the encoder does while finest tiles are still
/// being inferred. The threads are joined when the device goes.
struct PlayedDevice {
    std::mutex                 mutex;
    std::vector<std::uint32_t> calls;
    std::vector<std::thread>   threads;
    std::size_t                free_calls = 0;
    std::atomic<bool>          held {false};
    ~PlayedDevice()
    {
        held.store(false);
        for (std::thread& thread : threads) thread.join();
    }
};

/// The steps of the reference model's training the batched trainer takes, against its recipe's 3,000: enough for weights
/// whose corrections differ from tile to tile, so a tile scored with another tile's corrections changes the slide. The
/// model's quality is not what its tests check, and the whole recipe took two encodes past the tests' 180 s cap on CI's
/// arm runner (2026-12-14).
constexpr std::uint32_t BATCHED_TRAINER_STEPS = 20;

/// The reference model trained for BATCHED_TRAINER_STEPS steps of one tile, fp16, its inference handed @p batch_tiles
/// tiles a call: completed inline when @p device is null, else on @p device's threads.
IrisSlide::ModelTrainer batched_trainer(std::uint32_t batch_tiles, std::shared_ptr<PlayedDevice> device)
{
    return [batch_tiles, device](const IrisSlide::ModelTrainingInfo& info, IrisSlide::ModelTrained trained) {
        namespace N = IrisSlide::Model;
        std::vector<N::TrainingTile> tiles;
        for (const IrisSlide::ModelSample& sample : info.train) tiles.push_back({.decoded = sample.decoded, .source = sample.source});
        const N::TrainResult result = N::train({.train = tiles, .tile_length = info.tile_length,
                                                .recipe = {.steps = BATCHED_TRAINER_STEPS, .tiles = 1}, .threads = info.concurrency});
        IrisSlide::TrainedModel model = IrisSlide::model_of(result.weights, info.tile_length);
        model.batch_tiles = batch_tiles;
        if (device)
            model.correct = [device, inference = std::move(model.correct)](const IrisSlide::InferenceBatch& batch,
                                                                            IrisSlide::InferenceDone on_inferred) {
                const std::lock_guard lock(device->mutex);
                const bool is_held = device->calls.size() >= device->free_calls;
                device->calls.push_back(batch.tiles);
                // The thread names the device and owns no share of it: the test owns it, and its
                // destructor joins the threads, which a thread holding the last share would join itself.
                PlayedDevice* const played = device.get();
                device->threads.emplace_back([played, is_held, inference, batch, on_inferred = std::move(on_inferred)] {
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                    while (is_held && played->held.load()) std::this_thread::sleep_for(encoder_test::POLL);
                    // This call was taken already, so a refusal here completes it.
                    const Iris::Result handed = inference(batch, on_inferred);
                    if (handed.failed()) on_inferred(handed);
                });
                return Iris::Result::success();
            };
        trained(Iris::Result::success(), std::move(model));
        return Iris::Result::success();
    };
}
} // namespace

TEST_CASE("Every encode writes a log beside the slide with its finest layer's final PSNR, and no SSIM, the same for any worker count",
          "[Encode_25]")
{
    // Two worker counts, 2 and 4, where it was 1 and 4 (decided 2026-12-14 by the maintainer): an encode is
    // unlikely ever to run on one worker, so the log is held the same across counts encodes are run with, and one
    // worker's whole training had taken the encode past the tests' 180 s cap on CI's slower runners.
    // The CPU trainer at BATCHED_TRAINER_STEPS, threaded at the encode's worker count, in place of the reference
    // model's whole recipe, which took the two encodes 81 s on a Ryzen 7 5800X (2026-12-14): the log, and that it is
    // the same at any worker count, are what this test checks. The reference model's precision and gain are the
    // precision tests' (encoded_model), and its trainer's name the Z-stack's.
    std::vector<LogLines> scores;
    for (const std::uint32_t workers : {2U, 4U}) {
        ScratchFolder folder;
        IrisSlide::Encoder encoder;
        const IrisSlide::EncoderDesc desc {.source = folder.path / "tissue.dcm", .destination = folder.path,
                                           .encoding = IrisSlide::TILE_ENCODING_AV1, .quality = 80,
                                           .subsampling = IrisSlide::SUBSAMPLE_420, .concurrency = workers};
        const IrisSlide::EncoderCipher cipher {.model = EncoderModel::MODEL_CALLER, .samples = 8, .trainer = batched_trainer(1, nullptr)};
        REQUIRE(IrisSlide::create_encoder(desc, cipher, std::make_unique<TissueSource>(SLIDE), encoder).succeeded());
        REQUIRE(IrisSlide::dispatch_encoder(encoder).succeeded());
        const IrisSlide::EncoderProgress progress = wait_for(encoder);
        INFO(progress.error);
        REQUIRE(progress.state == IrisSlide::EncoderState::DONE);
        const LogLines lines = read_log(folder.path / "tissue.av1.log");
        CHECK(value_of(lines, "slide") == "tissue.av1.iris");
        CHECK(value_of(lines, "trainer") == "caller");
        CHECK(value_of(lines, "finest_tiles") == "24");
        const double decoded = std::stod(value_of(lines, "decoded_psnr_db"));
        const double model = std::stod(value_of(lines, "network_psnr_db"));
        const double final_psnr = std::stod(value_of(lines, "final_psnr_db"));
        CHECK(std::isfinite(decoded));
        // TissueWeighted_47.7: each pixel counted by its opacity, so the glass, the right half and all but lossless,
        // adds little to the tissue-weighted PSNR and lifts the whole tile's.
        const double tissue_decoded = std::stod(value_of(lines, "decoded_tissue_psnr_db"));
        INFO("decoded " << decoded << " dB, its tissue " << tissue_decoded << " dB");
        CHECK(tissue_decoded < decoded);
        INFO("against the lossless source: decoded " << decoded << " dB, the model " << model << " dB, final " << final_psnr << " dB");
        CHECK(model > decoded + MIN_MODEL_GAIN_DB);   // the model corrects the tiles toward their source
        CHECK(final_psnr >= model - 0.01);   // the codebook's entry 0 leaves a cell as the model made it
        // ScoreOnce_45.5 (decided 2026-12-11): PSNR alone, every finest tile; SSIM cost the encode more than its inference.
        CHECK(std::ranges::none_of(lines, [](const auto& line) { return line.first.ends_with("_ssim"); }));
        CHECK(std::stod(value_of(lines, "codebook_bits_per_cell")) < 5.0);   // 16 entries take 4 bits a cell uncoded, with room for the lanes
        scores.push_back(scores_of(lines));
    }
    CHECK(scores[0] == scores[1]);
}

#if IRIS_SLIDE_ONNX_RUNTIME
TEST_CASE("An encode asked for SSIM scores it through ONNX Runtime and writes it in the log beside each PSNR", "[Encode_25][trains_reference_model]")
{
    ScratchFolder folder;
    IrisSlide::Encoder encoder;
    const IrisSlide::EncoderDesc desc {.source = folder.path / "tissue.dcm", .destination = folder.path,
                                       .encoding = IrisSlide::TILE_ENCODING_AV1, .quality = 80,
                                       .subsampling = IrisSlide::SUBSAMPLE_420, .concurrency = 4};
    REQUIRE(IrisSlide::create_encoder(desc, {.samples = 8, .log_ssim = true}, std::make_unique<TissueSource>(SLIDE), encoder).succeeded());
    REQUIRE(IrisSlide::dispatch_encoder(encoder).succeeded());
    const IrisSlide::EncoderProgress progress = wait_for(encoder);
    INFO(progress.error);
    REQUIRE(progress.state == IrisSlide::EncoderState::DONE);
    const LogLines lines = read_log(folder.path / "tissue.av1.log");
    for (const char* key : {"decoded_ssim", "network_ssim", "codebook_ssim", "final_ssim"}) {
        INFO(key);
        const double ssim = std::stod(value_of(lines, key));
        CHECK(ssim > 0.0);
        CHECK(ssim <= 1.0);
    }
    CHECK(value_of(lines, "final_ssim") == value_of(lines, "codebook_ssim"));   // the last stage the slide carries
    // The cipher lifts it: the model and its codebook together (Av1AllIntra_47.3). The model alone need not: on real
    // slides it lowered SSIM while lifting PSNR even before all-intra (RMS2279 0.9267 against 0.9290 as decoded,
    // RMS2252 0.8519 against 0.8548, 2026-12-12), and on this source, all-intra, 0.862 against 0.882.
    CHECK(std::stod(value_of(lines, "final_ssim")) > std::stod(value_of(lines, "decoded_ssim")));
}
#endif

namespace {
/// D41, amended 2026-12-06: the reference model is fp16 or quantized uint8, inside the contract's binary16 tensors, its
/// codebook fitted against the encoder's integer inference. An encode of the reference model at @p precision: the
/// graph's operators as ONNX Runtime loads it (OrtReads_45.25), and @p log its log's `model_precision`. Each precision
/// a test case of its own, since each trains the reference model to its whole recipe (2026-12-14: the two in one case
/// took past the tests' 180 s cap on CI's arm runner).
std::vector<std::string> encoded_model(IrisSlide::ModelPrecision precision, std::string& log)
{
    ScratchFolder folder;
    const IrisSlide::Encoder encoder = start(std::make_unique<TissueSource>(SLIDE), folder.path, {.precision = precision, .samples = 8});
    const IrisSlide::EncoderProgress progress = wait_for(encoder);
    INFO(progress.error);
    REQUIRE(progress.state == IrisSlide::EncoderState::DONE);
    const IrisSlide::Slide slide = open_written(folder.path);
    IrisSlide::SlideInfo info;
    REQUIRE(IrisSlide::get_slide_info(slide, info).succeeded());
    IrisSlide::CipherGetInfo got;
    REQUIRE(IrisSlide::get_cipher({.slide = slide, .layer = static_cast<std::uint32_t>(info.extent.layers.size() - 1)}, got).succeeded());
    CHECK(got.model.contract == Iris::File::constants::ModelContracts::MODEL_CONTRACT_RGB_CORRECTIONS);
    CHECK(got.codebook.entries == IrisSlide::CODEBOOK_ENTRIES_DEFAULT);
    REQUIRE(got.model.serialized);
    const auto* bytes = static_cast<const std::uint8_t*>(got.model.serialized->data());
    for (const auto& entry : std::filesystem::directory_iterator(folder.path)) {
        if (entry.path().extension() != ".log") continue;
        const LogLines lines = read_log(entry.path());
        log = value_of(lines, "model_precision");
        const double decoded = std::stod(value_of(lines, "decoded_psnr_db")), model = std::stod(value_of(lines, "network_psnr_db"));
        INFO("against the lossless source: decoded " << decoded << " dB, the model " << model << " dB");
        CHECK(model > decoded + MIN_MODEL_GAIN_DB);   // the model, quantized or not, corrects the tiles toward their source
    }
    return encoder_test::loaded_model(std::span(bytes, got.model.serialized->size())).ops;
}
} // namespace

// RTM Encode_20, Encode_22
TEST_CASE("An encode asked for the uint8 reference model writes its quantized graph and names the precision in its log",
          "[Encode_20][Encode_22][trains_reference_model]")
{
    std::string log;
    const std::vector<std::string> quantized = encoded_model(IrisSlide::ModelPrecision::MODEL_UINT8, log);
    CHECK(log == "uint8");
    CHECK(quantized == std::vector<std::string> {"QuantizeLinear", "QLinearConv", "QLinearConv", "DequantizeLinear"});
    // The default, fp16 for every slide, is checked where those encodes and their logs already are.
}

// RTM Encode_20, Encode_22
TEST_CASE("An encode asked for the fp16 reference model writes its unquantized graph and names the precision in its log",
          "[Encode_20][Encode_22][trains_reference_model]")
{
    std::string log;
    const std::vector<std::string> unquantized = encoded_model(IrisSlide::ModelPrecision::MODEL_FP16, log);
    CHECK(log == "fp16");
    CHECK(unquantized == std::vector<std::string> {"Conv", "Relu", "Conv"});   // fp16 asked for: Convs
}

#if IRIS_SLIDE_ONNX_RUNTIME
// RTM Encode_44 (D49 amended 2026-12-18): the slide's model runs on the device ONNX Runtime's preference takes, a GPU
// plugin's found beside ONNX Runtime's own library where one lies there, its CPU otherwise, and the log names that provider.
TEST_CASE("The encoder's model runs on the provider ONNX Runtime prefers and its log names it", "[Encode_44][trains_reference_model]")
{
    ScratchFolder folder;
    const IrisSlide::Encoder encoder = start(std::make_unique<TissueSource>(SLIDE), folder.path, {.samples = 8});
    const IrisSlide::EncoderProgress progress = wait_for(encoder);
    INFO(progress.error);
    REQUIRE(progress.state == IrisSlide::EncoderState::DONE);
    const std::string preferred = IrisSlide::preferred_onnx_provider().name;
    INFO("ONNX Runtime prefers " << preferred);
    CHECK_FALSE(preferred.empty());
    for (const auto& entry : std::filesystem::directory_iterator(folder.path))
        if (entry.path().extension() == ".log") CHECK(value_of(read_log(entry.path()), "inference_provider") == preferred);
}
#endif

TEST_CASE("A Z-stack's log scores its in-focus plane, the one Iris-Slide shows", "[Encode_25]")
{
    // Decided 2026-12-03: a Z-stack is scored on the plane a viewer opens on (shown_plane, the middle),
    // where it was scored on its first plane, in an emulated stack the most blurred. Here the outer
    // planes are flat gray, so a score of the first plane is all but lossless.
    ScratchFolder folder;
    IrisSlide::Encoder encoder;
    const IrisSlide::EncoderDesc desc {.source = folder.path / "tissue.dcm", .destination = folder.path,
                                       .encoding = IrisSlide::TILE_ENCODING_AV1, .quality = 80,
                                       .subsampling = IrisSlide::SUBSAMPLE_420, .concurrency = 4};
    REQUIRE(IrisSlide::create_encoder(desc, {.model = EncoderModel::MODEL_NONE}, std::make_unique<FocusedStackSource>(SLIDE), encoder).succeeded());
    REQUIRE(IrisSlide::dispatch_encoder(encoder).succeeded());
    const IrisSlide::EncoderProgress progress = wait_for(encoder);
    INFO(progress.error);
    REQUIRE(progress.state == IrisSlide::EncoderState::DONE);
    const LogLines lines = read_log(folder.path / "tissue.av1.log");
    const double decoded = std::stod(value_of(lines, "decoded_psnr_db"));
    INFO("decoded PSNR " << decoded << " dB");
    CHECK(std::isfinite(decoded));
    CHECK(decoded < FLAT_PLANE_PSNR_DB);   // the tissue's error, where a flat plane's is all but none
}

TEST_CASE("A Z-stack's model is trained on its in-focus plane, the one Iris-Slide shows", "[Encode_21][Encode_25][trains_reference_model]")
{
    // Decided 2026-12-03: the samples are chosen, decoded and scored on the plane a viewer opens on,
    // where they were taken from the first plane, in an emulated stack the most blurred, and a model
    // trained there made the in-focus plane worse. Here only the middle plane holds tissue, so a
    // model trained on the first finds nothing to train on.
    ScratchFolder folder;
    IrisSlide::Encoder encoder;
    const IrisSlide::EncoderDesc desc {.source = folder.path / "tissue.dcm", .destination = folder.path,
                                       .encoding = IrisSlide::TILE_ENCODING_AV1, .quality = 80,
                                       .subsampling = IrisSlide::SUBSAMPLE_420, .concurrency = 4};
    REQUIRE(IrisSlide::create_encoder(desc, {.samples = 8}, std::make_unique<FocusedStackSource>(SLIDE), encoder).succeeded());
    REQUIRE(IrisSlide::dispatch_encoder(encoder).succeeded());
    const IrisSlide::EncoderProgress progress = wait_for(encoder);
    INFO(progress.error);
    REQUIRE(progress.state == IrisSlide::EncoderState::DONE);
    const LogLines lines = read_log(folder.path / "tissue.av1.log");
    CHECK(value_of(lines, "trainer") == "cpu");
    CHECK(value_of(lines, "model_precision") == "fp16");   // the default for every slide, a Z-stack included
    // A model at all: samples taken from the first plane, which holds no tissue, would have left the slide without one.
    CHECK(std::stod(value_of(lines, "network_psnr_db")) > 0.0);
    const double tissue_decoded = std::stod(value_of(lines, "decoded_tissue_psnr_db"));
    INFO("tissue-weighted decoded PSNR " << tissue_decoded << " dB");
    CHECK(tissue_decoded < FLAT_PLANE_PSNR_DB);   // the in-focus plane's tissue, where a flat plane's is all but lossless
}

TEST_CASE("A trainer that fails fails the encode with its message, and no slide is left", "[Encode_22]")
{
    ScratchFolder folder;
    const IrisSlide::EncoderCipher cipher {
        .model = EncoderModel::MODEL_CALLER,
        .samples = 4,
        .trainer = [](const IrisSlide::ModelTrainingInfo&, IrisSlide::ModelTrained trained) {
            trained(Iris::Result::failure(Iris::Domain::IRIS_SLIDE, IrisSlide::SlideError::ENCODER_FAILED, "the GPU went away"), {});
            return Iris::Result::success();
        }};
    const IrisSlide::Encoder encoder = start(std::make_unique<TissueSource>(SLIDE), folder.path, cipher);
    const IrisSlide::EncoderProgress progress = wait_for(encoder);
    CHECK(progress.state == IrisSlide::EncoderState::FAILED);
    CHECK_THAT(progress.error, ContainsSubstring("the GPU went away"));
    CHECK_FALSE(std::filesystem::exists(folder.path / "tissue.av1.iris"));
}

TEST_CASE("A trainer that refuses to train fails the encode naming why, its completion never called, and no slide is left", "[Encode_22]")
{
    // DeviceHooksResult_45.39: a trainer is an API boundary, so it refuses by its Result and lets no exception out; a
    // refusal calls no completion, and the encode ends on the Result alone.
    ScratchFolder folder;
    const IrisSlide::EncoderCipher cipher {
        .model = EncoderModel::MODEL_CALLER,
        .samples = 4,
        .trainer = [](const IrisSlide::ModelTrainingInfo&, const IrisSlide::ModelTrained&) {
            return Iris::Result::failure(Iris::Domain::IRIS_SLIDE, IrisSlide::SlideError::ENCODER_FAILED, "no GPU to train on");
        }};
    const IrisSlide::Encoder encoder = start(std::make_unique<TissueSource>(SLIDE), folder.path, cipher);
    const IrisSlide::EncoderProgress progress = wait_for(encoder);
    CHECK(progress.state == IrisSlide::EncoderState::FAILED);
    CHECK_THAT(progress.error, ContainsSubstring("the slide's model trainer refused to train: no GPU to train on"));
    CHECK_FALSE(std::filesystem::exists(folder.path / "tissue.av1.iris"));
}

TEST_CASE("An encoder cipher the encoder cannot honor is refused by name before the source is read", "[Encode_22]")
{
    ScratchFolder folder;
    const auto refused = [&folder](const IrisSlide::EncoderCipher& cipher, const std::string& names) {
        IrisSlide::Encoder encoder;
        const IrisSlide::EncoderDesc desc {.source = folder.path / "tissue.dcm", .destination = folder.path};
        const Iris::Result created = IrisSlide::create_encoder(desc, cipher, std::make_unique<TissueSource>(SLIDE), encoder);
        CHECK(created.failed());
        CHECK_THAT(created.message, ContainsSubstring(names));
    };
    refused({.model = EncoderModel::MODEL_CALLER}, "MODEL_CALLER was asked for with no trainer");
    refused({.trainer = [](const IrisSlide::ModelTrainingInfo&, IrisSlide::ModelTrained) { return Iris::Result::success(); }},
            "a trainer was given with a model other than MODEL_CALLER");
    refused({.codebook_entries = 1}, "a codebook of 1 entries");
    refused({.codebook_lambda = -1.F}, "a codebook lambda of -1");
    refused({.samples = 0}, "0 samples");
    refused({.precision = static_cast<IrisSlide::ModelPrecision>(2)}, "precision 2 is not one ModelPrecision names");
    refused({.model = EncoderModel::MODEL_NONE, .precision = IrisSlide::ModelPrecision::MODEL_UINT8}, "precision uint8 was asked for with a model other than MODEL_REFERENCE");
    refused({.model = EncoderModel::MODEL_CALLER, .precision = IrisSlide::ModelPrecision::MODEL_FP16,
             .trainer = [](const IrisSlide::ModelTrainingInfo&, IrisSlide::ModelTrained) { return Iris::Result::success(); }},
            "precision fp16 was asked for with a model other than MODEL_REFERENCE");

}


TEST_CASE("A slide of glass alone has no tissue to train on and is written without a cipher", "[Encode_21]")
{
    ScratchFolder folder;
    bool called = false;
    const IrisSlide::EncoderCipher cipher {
        .model = EncoderModel::MODEL_CALLER,
        .trainer = [&called](const IrisSlide::ModelTrainingInfo&, IrisSlide::ModelTrained trained) {
            called = true;
            trained(Iris::Result::success(), stub_model());
            return Iris::Result::success();
        }};
    const IrisSlide::Encoder encoder = start(std::make_unique<TissueSource>(SLIDE, true), folder.path, cipher);
    const IrisSlide::EncoderProgress progress = wait_for(encoder);
    INFO(progress.error);
    REQUIRE(progress.state == IrisSlide::EncoderState::DONE);
    CHECK_FALSE(called);
    IrisSlide::CipherGetInfo got;
    REQUIRE(IrisSlide::get_cipher({.slide = open_written(folder.path), .layer = 0}, got).succeeded());
    CHECK_FALSE(got.model.serialized);
}

TEST_CASE("A caller's trainer the encoder never calls, on a slide of glass alone, is let go once the encode is done",
          "[Encode_22]")
{
    // The encoder holds a caller's trainer only until it calls it or the encode ends, so one that is
    // never called is not kept for the encoder's lifetime (style guide, Resources).
    ScratchFolder folder;
    auto token = std::make_shared<int>(0);
    const std::weak_ptr<int> held = token;
    IrisSlide::Encoder encoder;
    {   // the test's cipher goes, so only the encoder's copy holds the trainer
        const IrisSlide::EncoderCipher cipher {
            .model = EncoderModel::MODEL_CALLER,
            .trainer = [token](const IrisSlide::ModelTrainingInfo&, IrisSlide::ModelTrained trained) {
                trained(Iris::Result::success(), stub_model());
                return Iris::Result::success();
            }};
        token.reset();
        encoder = start(std::make_unique<TissueSource>(SLIDE, true), folder.path, cipher);
    }
    const IrisSlide::EncoderProgress progress = wait_for(encoder);
    INFO(progress.error);
    REQUIRE(progress.state == IrisSlide::EncoderState::DONE);
    CHECK(held.expired());
}

TEST_CASE("A trainer that completes after its encode was interrupted and dropped reaches nothing", "[Encode_22]")
{
    ScratchFolder folder;
    std::atomic<bool> handed {false};
    IrisSlide::ModelTrained kept;
    const IrisSlide::EncoderCipher cipher {
        .model = EncoderModel::MODEL_CALLER,
        .samples = 4,
        .trainer = [&kept, &handed](const IrisSlide::ModelTrainingInfo&, IrisSlide::ModelTrained trained) {
            kept = trained;   // completed later, below
            handed.store(true);
            return Iris::Result::success();
        }};
    {
        const IrisSlide::Encoder encoder = start(std::make_unique<TissueSource>(SLIDE), folder.path, cipher);
        while (!handed.load()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        REQUIRE(IrisSlide::interrupt_encoder(encoder).succeeded());
    }   // the encoder dropped
    kept(Iris::Result::success(), stub_model());   // reaches nothing, and does not crash
    CHECK_FALSE(std::filesystem::exists(folder.path / "tissue.av1.iris"));
}

TEST_CASE("A late completion whose model's inference holds the encoder's last handle returns, and the encoder is freed", "[Encode_22]")
{
    // The completion of an encode that has stopped leaves the model it was handed; the model ends
    // with the call, after the completion's lock is released, since its inference here holds the
    // encoder's last handle, whose destruction takes that lock. A run that deadlocks fails by the
    // deadline, its thread left behind.
    ScratchFolder folder;
    std::atomic<bool> handed {false};
    IrisSlide::ModelTrained kept;
    const IrisSlide::EncoderCipher cipher {
        .model = EncoderModel::MODEL_CALLER,
        .samples = 4,
        .trainer = [&kept, &handed](const IrisSlide::ModelTrainingInfo&, IrisSlide::ModelTrained trained) {
            kept = trained;   // completed later, below
            handed.store(true);
            return Iris::Result::success();
        }};
    IrisSlide::Encoder encoder = start(std::make_unique<TissueSource>(SLIDE), folder.path, cipher);
    const auto handed_by = std::chrono::steady_clock::now() + RELEASE_WAIT;
    while (!handed.load() && std::chrono::steady_clock::now() < handed_by) std::this_thread::sleep_for(encoder_test::POLL);
    REQUIRE(handed.load());
    REQUIRE(IrisSlide::interrupt_encoder(encoder).succeeded());
    const std::weak_ptr<const void> held = encoder;
    IrisSlide::TrainedModel model = stub_model();
    model.correct = [encoder = std::move(encoder), stub = std::move(model.correct)](const IrisSlide::InferenceBatch& batch,
                                                                                  IrisSlide::InferenceDone on_inferred) {
        return stub(batch, std::move(on_inferred));
    };   // the test holds no handle: the model's inference holds the last
    const auto returned = std::make_shared<std::atomic<bool>>(false);
    std::thread([kept, model = std::move(model), returned]() mutable noexcept {
        kept(Iris::Result::success(), std::move(model));
        returned->store(true);
    }).detach();
    const auto deadline = std::chrono::steady_clock::now() + RELEASE_WAIT;
    while (!returned->load() && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(encoder_test::POLL);
    CHECK(returned->load());
    CHECK(held.expired());
}

/// How long the test waits for every tile to be written, or for a batch to be handed: the model trains first, briefly.
constexpr std::chrono::seconds WRITTEN_WAIT {60};

/// The bytes of the file at @p path, mapped through Iris::create_memory (ARCHITECTURE: every file read
/// through Iris::Memory) and copied out.
std::vector<std::uint8_t> file_bytes(const std::filesystem::path& path)
{
    INFO(path.string());
    const std::uint64_t size = std::filesystem::file_size(path);
    Iris::Memory memory;
    REQUIRE(Iris::create_memory({.capacity = size, .filepath = path, .read_only = true}, memory).succeeded());
    const auto* base = static_cast<const std::uint8_t*>(memory.base());
    return {base, base + size};
}

TEST_CASE("An inference handed batches of tiles that completes after its call returns writes the slide the inline one writes", "[Encode_29]")
{
    // InferenceHookBatched_45.3: a device's inference takes N tiles a call (TrainedModel::batch_tiles) and
    // completes from its own thread; the encoder hands it the samples and the finest tiles in groups of N
    // in row-major order, the last of each fewer, and seals the slide once every tile is scored. 8 samples
    // in batches of 5 are 5 and 3; 24 finest tiles are 5, 5, 5, 5 and 4.
    constexpr std::uint32_t BATCH = 5;
    ScratchFolder inline_folder, device_folder;
    {
        IrisSlide::Encoder encoder = start(std::make_unique<TissueSource>(SLIDE), inline_folder.path,
                                           {.model = EncoderModel::MODEL_CALLER, .samples = 8, .trainer = batched_trainer(1, nullptr)});
        const IrisSlide::EncoderProgress progress = wait_for(encoder);
        INFO(progress.error);
        REQUIRE(progress.state == IrisSlide::EncoderState::DONE);
    }
    const auto device = std::make_shared<PlayedDevice>();
    device->free_calls = 2;   // the samples' two runs; the finest tiles' runs are held
    device->held.store(true);
    {
        IrisSlide::Encoder encoder = start(std::make_unique<TissueSource>(SLIDE), device_folder.path,
                                           {.model = EncoderModel::MODEL_CALLER, .samples = 8, .trainer = batched_trainer(BATCH, device)});
        // Every tile written, and the finest tiles' runs still held: the slide is not sealed until they
        // complete, since their indices are laid down with the cipher.
        IrisSlide::EncoderProgress progress;
        const auto written_by = std::chrono::steady_clock::now() + WRITTEN_WAIT;
        do {
            std::this_thread::sleep_for(encoder_test::POLL);
            REQUIRE(IrisSlide::encoder_progress(encoder, progress).succeeded());
        } while (progress.fraction < 1.F && progress.state == IrisSlide::EncoderState::ACTIVE && std::chrono::steady_clock::now() < written_by);
        // A negative check: a seal that did not wait would have had 200 ms to reach DONE, and a correct
        // encode stays ACTIVE however long the hold lasts, so the pause cannot make this check fail wrongly.
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        REQUIRE(IrisSlide::encoder_progress(encoder, progress).succeeded());
        INFO(progress.error);
        CHECK(progress.fraction == 1.F);
        CHECK(progress.state == IrisSlide::EncoderState::ACTIVE);
        device->held.store(false);
        progress = wait_for(encoder);
        INFO(progress.error);
        REQUIRE(progress.state == IrisSlide::EncoderState::DONE);
    }
    std::vector<std::uint32_t> calls;
    {
        const std::lock_guard lock(device->mutex);
        calls = device->calls;
    }
    std::sort(calls.begin(), calls.end());
    CHECK(calls == std::vector<std::uint32_t>{3, 4, 5, 5, 5, 5, 5});
    const auto inline_slide = file_bytes(inline_folder.path / "tissue.av1.iris");
    const auto device_slide = file_bytes(device_folder.path / "tissue.av1.iris");
    REQUIRE(!inline_slide.empty());
    CHECK(inline_slide == device_slide);
}

TEST_CASE("A trainer's inference of 0 tiles a batch, or more than INFERENCE_BATCH_MAX, fails the encode naming it", "[Encode_29]")
{
    const std::uint32_t batch_tiles = GENERATE(0U, IrisSlide::INFERENCE_BATCH_MAX + 1);
    ScratchFolder folder;
    // The batch is refused as the model is handed back, whatever the model: a stub, so the case trains nothing (on a
    // 4-core arm runner the reference model's two trainings took past the tests' 180 s cap, 2026-12-14).
    const auto trainer = [batch_tiles](const IrisSlide::ModelTrainingInfo&, IrisSlide::ModelTrained trained) {
        IrisSlide::TrainedModel model = stub_model();
        model.batch_tiles = batch_tiles;
        trained(Iris::Result::success(), std::move(model));
        return Iris::Result::success();
    };
    IrisSlide::Encoder encoder = start(std::make_unique<TissueSource>(SLIDE), folder.path,
                                       {.model = EncoderModel::MODEL_CALLER, .samples = 8, .trainer = trainer});
    const IrisSlide::EncoderProgress progress = wait_for(encoder);
    REQUIRE(progress.state == IrisSlide::EncoderState::FAILED);
    CHECK_THAT(progress.error, ContainsSubstring("an inference of " + std::to_string(batch_tiles) + " tiles a batch"));
}

TEST_CASE("A caller's inference that refuses its batch fails the encode naming why, and is let go", "[Encode_22][Encode_29]")
{
    // DeviceHooksResult_45.39: an inference is an API boundary, so it refuses by its Result and lets no exception out; a
    // refused batch calls no completion, so the encoder returns that completion's share of the claim itself.
    ScratchFolder folder;
    auto token = std::make_shared<int>(0);
    const std::weak_ptr<int> held = token;
    IrisSlide::Encoder encoder;
    {
        const IrisSlide::EncoderCipher cipher {
            .model = EncoderModel::MODEL_CALLER,
            .samples = 8,
            .trainer = [token](const IrisSlide::ModelTrainingInfo&, IrisSlide::ModelTrained trained) {
                IrisSlide::TrainedModel model = stub_model();
                model.correct = [token](const IrisSlide::InferenceBatch&, const IrisSlide::InferenceDone&) noexcept {
                    return Iris::Result::failure(Iris::Domain::IRIS_SLIDE, IrisSlide::SlideError::ENCODER_FAILED, "the device was lost");
                };
                trained(Iris::Result::success(), std::move(model));
                return Iris::Result::success();
            }};
        token.reset();
        encoder = start(std::make_unique<TissueSource>(SLIDE), folder.path, cipher);
    }
    const IrisSlide::EncoderProgress progress = wait_for(encoder);
    REQUIRE(progress.state == IrisSlide::EncoderState::FAILED);
    CHECK_THAT(progress.error, ContainsSubstring("the slide's model inference refused its batch: the device was lost"));
    CHECK(expires_within(held));
}

/// What an inference's calls see of its own release: the calls in progress, and whether its last copy went
/// while one was.
struct CallWatch {
    std::atomic<int>  in_calls {0};
    std::atomic<int>  calls {0};
    std::atomic<bool> released_in_call {false};
    std::atomic<bool> hold_first {true};   // the first call, the samples', stays inside its call while set
};
/// Held by an inference's closure alone, so it goes with the closure's last copy.
struct CallSentinel {
    std::shared_ptr<CallWatch> watch;
    ~CallSentinel()
    {
        if (watch->in_calls.load() > 0) watch->released_in_call.store(true);
    }
};

TEST_CASE("The seal lets go of an inference only once every call into it has returned, a call that completed first included", "[Encode_22][Encode_29][trains_reference_model]")
{
    // The samples go to the inference in one batch of 8, which it completes from a thread of its own and
    // then stays inside its call until the test lets it go: the completion starts the tiles, so the slide is
    // written and sealed while that call has not returned, and the inference must outlive the call. A finest
    // tile's call returns before its tile is done, so only the samples' call can still be running at the seal.
    ScratchFolder folder;
    const auto watch = std::make_shared<CallWatch>();
    {
        const IrisSlide::EncoderCipher cipher {
            .model = EncoderModel::MODEL_CALLER,
            .samples = 8,
            .trainer = [watch](const IrisSlide::ModelTrainingInfo& info, IrisSlide::ModelTrained trained) {
                IrisSlide::reference_trainer(IrisSlide::ModelPrecision::MODEL_FP16)(
                    info, [watch, trained](Iris::Result result, IrisSlide::ReferenceModel made) {
                        IrisSlide::TrainedModel model = std::move(made.model);
                        const auto sentinel = std::make_shared<CallSentinel>(CallSentinel {.watch = watch});
                        model.batch_tiles = 8;
                        model.correct = [sentinel, inference = std::move(model.correct)](const IrisSlide::InferenceBatch& batch,
                                                                                         IrisSlide::InferenceDone on_inferred) {
                            // The call's own handle: what follows the completion reads nothing of the closure.
                            const std::shared_ptr<CallWatch> own = sentinel->watch;
                            own->in_calls.fetch_add(1);
                            const bool is_first = own->calls.fetch_add(1) == 0;
                            Iris::Result handed = Iris::Result::success();
                            std::thread([&handed, &inference, &batch, &on_inferred] { handed = inference(batch, on_inferred); }).join();
                            while (is_first && own->hold_first.load()) std::this_thread::sleep_for(encoder_test::POLL);
                            own->in_calls.fetch_sub(1);
                            return handed;
                        };
                        trained(std::move(result), std::move(model));
                    });
                return Iris::Result::success();
            }};
        IrisSlide::Encoder encoder = start(std::make_unique<TissueSource>(SLIDE), folder.path, cipher);
        const IrisSlide::EncoderProgress progress = wait_for(encoder);
        INFO(progress.error);
        CHECK(progress.state == IrisSlide::EncoderState::DONE);
        watch->hold_first.store(false);
        const auto returned_by = std::chrono::steady_clock::now() + RELEASE_WAIT;
        while (watch->in_calls.load() > 0 && std::chrono::steady_clock::now() < returned_by) std::this_thread::sleep_for(encoder_test::POLL);
    }
    CHECK_FALSE(watch->released_in_call.load());
}

TEST_CASE("An interrupted encode lets go of an inference that holds its encoder once the batches it was handed complete", "[Encode_22][Encode_29]")
{
    // The device holds every batch, so the encode is interrupted with the samples' batches in flight; the
    // inference holds the encoder's last handle once the test drops its own. The batches complete after
    // the interrupt, whose pool runs no task any more: the encoder still lets the inference go, and is
    // freed with it.
    ScratchFolder folder;
    const auto device = std::make_shared<PlayedDevice>();
    device->held.store(true);
    std::weak_ptr<IrisSlide::Encoder::element_type> encoder_held;
    {   // the slot and the test's handle go with this scope: only the inference holds the encoder after it
        const auto slot = std::make_shared<IrisSlide::Encoder>();
        const IrisSlide::ModelTrainer batched = batched_trainer(4, device);
        const IrisSlide::EncoderCipher cipher {
            .model = EncoderModel::MODEL_CALLER,
            .samples = 8,
            .trainer = [batched, slot](const IrisSlide::ModelTrainingInfo& info, IrisSlide::ModelTrained trained) {
                return batched(info, [slot, trained](Iris::Result result, IrisSlide::TrainedModel model) {
                    model.correct = [slot, inference = std::move(model.correct)](const IrisSlide::InferenceBatch& batch,
                                                                                IrisSlide::InferenceDone on_inferred) {
                        return inference(batch, std::move(on_inferred));
                    };
                    trained(std::move(result), std::move(model));
                });
            }};
        IrisSlide::Encoder encoder = start(std::make_unique<TissueSource>(SLIDE), folder.path, cipher);
        encoder_held = encoder;
        *slot = encoder;
        const auto handed_by = std::chrono::steady_clock::now() + WRITTEN_WAIT;
        bool is_handed = false;
        while (!is_handed && std::chrono::steady_clock::now() < handed_by) {
            std::this_thread::sleep_for(encoder_test::POLL);
            const std::lock_guard lock(device->mutex);
            is_handed = !device->calls.empty();
        }
        REQUIRE(is_handed);
        REQUIRE(IrisSlide::interrupt_encoder(encoder).succeeded());
    }
    device->held.store(false);
    CHECK(expires_within(encoder_held));
}

#if IRIS_SLIDE_ONNX_RUNTIME
#include "IrisSlideModelValidation.hpp"
#include "IrisSlideModel.hpp"

namespace {
/// Two of the tissue source's tiles as its source holds them and as a coarse decode would give
/// them back, each value scaled by 9/10 and raised by 10 (saturated at 8 bits), the pairs the
/// validation cases train and check a model on.
struct ValidationTiles {
    std::vector<std::vector<std::uint8_t>> decoded, original;
};
ValidationTiles validation_tiles()
{
    constexpr int EIGHT_BIT_MAX = std::numeric_limits<std::uint8_t>::max();
    constexpr int SCALE_NUMERATOR = 9, SCALE_DENOMINATOR = 10, LIFT = 10;
    TissueSource source(SLIDE);
    ValidationTiles tiles;
    for (std::uint32_t x = 0; x < 2; ++x) {
        std::vector<std::uint8_t> rgba(std::size_t{TILE} * TILE * 4);
        source.read_tile(x, 0, rgba);
        std::vector<std::uint8_t> rgb(std::size_t{TILE} * TILE * 3), shifted(rgb.size());
        for (std::size_t p = 0; p < std::size_t{TILE} * TILE; ++p)
            for (std::size_t ch = 0; ch < 3; ++ch) {
                rgb[p * 3 + ch] = rgba[p * 4 + ch];
                shifted[p * 3 + ch] = static_cast<std::uint8_t>(std::min(EIGHT_BIT_MAX, rgba[p * 4 + ch] * SCALE_NUMERATOR / SCALE_DENOMINATOR + LIFT));
            }
        tiles.original.push_back(std::move(rgb));
        tiles.decoded.push_back(std::move(shifted));
    }
    return tiles;
}
} // namespace

// RTM Encode_24: the trained model run through ONNX Runtime before it is embedded.
TEST_CASE("With validation, the reference model runs in ONNX Runtime as its own inference does, and is embedded", "[Encode_24][trains_reference_model]")
{
    ScratchFolder folder;
    const IrisSlide::Encoder encoder = start(std::make_unique<TissueSource>(SLIDE), folder.path, {.samples = 8, .validate = true});
    const IrisSlide::EncoderProgress progress = wait_for(encoder);
    INFO(progress.error);
    REQUIRE(progress.state == IrisSlide::EncoderState::DONE);
}

TEST_CASE("Validation runs the encoder's own inference, ONNX Runtime's run of the slide's graph, for the fp16 and the uint8 model", "[Encode_24][Encode_29]")
{
    // OrtInference_45.14: the reference model's inference (model_of) is ONNX Runtime's run of the very graph
    // validation loads on its CPU, so where ONNX Runtime prefers its CPU validation finds no difference, for either
    // precision. Where it prefers a GPU plugin (RTM Encode_44), the GPU's arithmetic differs from the CPU's in the last
    // bits, and validation holds it to the bar it holds every model to (ONNX_RUNTIME_AGREEMENT); how ONNX Runtime's
    // run agrees with the model's own arithmetic is model_test.cpp's (the exact integer run, the fp16 run's bar).
    namespace N = IrisSlide::Model;
    const ValidationTiles tiles = validation_tiles();
    const auto& decoded = tiles.decoded;
    const auto& original = tiles.original;
    const std::vector<N::TrainingTile> train {{.decoded = decoded[0], .source = original[0]}};
    const N::TrainResult result = N::train({.train = train, .tile_length = TILE, .recipe = {.steps = 100, .tiles = 1}, .threads = 4});
    const std::vector<std::span<const std::uint8_t>> calibration {decoded[0]};
    const std::vector<IrisSlide::ModelSample> samples {{.decoded = decoded[1], .source = original[1]}, {.decoded = decoded[0], .source = original[0]}};
    const bool is_cpu = IrisSlide::preferred_onnx_provider().name == IrisSlide::CPU_PROVIDER;
    INFO("ONNX Runtime prefers " << IrisSlide::preferred_onnx_provider().name);
    for (const bool quantized : {false, true}) {
        INFO((quantized ? "uint8" : "fp16") << " model");
        const IrisSlide::TrainedModel model = quantized ? IrisSlide::model_of(N::quantize(N::fold(result.weights), calibration, TILE), TILE)
                                                        : IrisSlide::model_of(result.weights, TILE);
        REQUIRE(model.correct);
        std::vector<std::vector<float>> inferred;
        for (const auto& sample : samples) {
            inferred.emplace_back(sample.decoded.size());
            bool is_done = false;
            const Iris::Result handed = model.correct({.tile_length = TILE, .tiles = 1, .decoded = sample.decoded, .corrections = inferred.back()},
                                                      [&is_done](const Iris::Result& ran) {
                                                          INFO(ran.message);
                                                          CHECK(ran.succeeded());
                                                          is_done = true;
                                                      });
            INFO(handed.message);
            REQUIRE(handed.succeeded());
            REQUIRE(is_done);   // the reference inference completes before it returns
        }
        const IrisSlide::ModelValidation found = IrisSlide::validate_model(model, samples, inferred, TILE);
        CHECK(found.samples == 2);
        if (is_cpu) CHECK(found.largest_difference == 0.F);
        else CHECK(found.largest_difference <= IrisSlide::ONNX_RUNTIME_AGREEMENT);
    }
}

TEST_CASE("A model whose graph disagrees with its inference fails validation by name", "[Encode_24]")
{
    // A model ONNX Runtime cannot load is refused before validation (ModelChecked_45.22's own test). Here a real
    // graph adds 0.0625 to every value while its inference claims no correction at all: the two disagree.
    namespace N = IrisSlide::Model;
    N::Weights weights {};
    for (std::size_t at = 0; at < weights.second_bias.size(); ++at) weights.second_bias[at] = 0.25F;
    const auto onnx = N::onnx_model(N::fold(weights));
    auto disagreeing = std::make_shared<IrisSlide::TrainedModel>(stub_model());
    disagreeing->onnx.assign(onnx.begin(), onnx.end());
    ScratchFolder folder;
    const IrisSlide::EncoderCipher cipher {
        .model = EncoderModel::MODEL_CALLER, .samples = 4,
        .trainer = [disagreeing](const IrisSlide::ModelTrainingInfo&, IrisSlide::ModelTrained trained) {
            trained(Iris::Result::success(), *disagreeing);
            return Iris::Result::success();
        },
        .validate = true};
    const IrisSlide::Encoder encoder = start(std::make_unique<TissueSource>(SLIDE), folder.path, cipher);
    const IrisSlide::EncoderProgress progress = wait_for(encoder);
    CHECK(progress.state == IrisSlide::EncoderState::FAILED);
    CHECK_THAT(progress.error, ContainsSubstring("differ from its own inference"));
}
#else
TEST_CASE("Validation asked for in a build without ONNX Runtime is refused, naming the build option", "[Encode_24]")
{
    ScratchFolder folder;
    IrisSlide::Encoder encoder;
    const IrisSlide::EncoderDesc desc {.source = folder.path / "tissue.dcm", .destination = folder.path};
    const Iris::Result created = IrisSlide::create_encoder(desc, {.validate = true}, std::make_unique<TissueSource>(SLIDE), encoder);
    CHECK(created.failed());
    CHECK_THAT(created.message, ContainsSubstring("IRIS_SLIDE_ONNX_RUNTIME=ON"));
}
#endif
