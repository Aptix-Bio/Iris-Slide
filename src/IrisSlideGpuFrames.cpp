//
//  IrisSlideGpuFrames.cpp
//  RTM Encode_36
//  Iris
//
//  Workers hand batches to the decode's thread through Iris::FIFO::Queue and wake it with an atomic count's notify, so
//  a handover takes no lock. The thread alone uses the device: it takes the batches handed over, completes each run
//  whose submission has finished (its frames copied out of the run's host-cached read-back, which the run's next batch
//  reuses), starts waiting batches on free runs (the codestreams and blocks written once into the run's mapped upload
//  memory, copied on the GPU into device-local buffers, Iris-HTJ2K's record_frames, the pixels and statuses copied
//  back), and, with a batch on the GPU, waits for the oldest a millisecond at a time, so a batch handed over meanwhile
//  starts; with none, it sleeps until a batch is handed over.
//
#include "IrisSlideGpuFrames.hpp"

#include <IrisQueue.hpp>

#include <atomic>
#include <chrono>
#include <cstring>
#include <concepts>
#include <deque>
#include <optional>
#include <stdexcept>
#include <thread>
#include <vector>

#include "IrisSlideGpuDevice.hpp"

namespace IrisSlide {
namespace {
namespace Htj2k = Iris::Htj2k;
using Device = GpuDevice_t;
/// The most batches on the GPU at once, each a run of its own buffers, so the thread stages one while the GPU decodes
/// another. The runs are made as batches need them: a batch takes the lowest free run and a run is made only when none
/// is free, so a slide that needs few holds few; this bound keeps a burst from holding device memory without limit.
constexpr std::size_t RUNS_MAX = 16;
/// The most frames a batch holds, Iris-Slide's own (Iris-HTJ2K leaves it to its consumer, decided 2026-12-14): 32 frames
/// of 240 x 240 are 22 MiB of planes, and on RMS2272 a batch of 32 matched 64 and beat 8 and 16 (measured 2026-12-13, the
/// encode's tile phase 17.0 s, 17.2 s and 17.5 s at 32, 64 and 16).
constexpr std::uint32_t FRAMES_MAX = 32;
/// The most bytes of planes a batch holds: the 128 MiB every Vulkan device lets a storage buffer bind.
constexpr std::uint64_t PLANE_BYTES_MAX = std::uint64_t {128} << 20;
/// How long the thread waits for its oldest batch at a time before it takes the batches handed over meanwhile.
constexpr auto WAIT_BOUND = std::chrono::milliseconds(1);

void require (const Iris::Result& result, const char* what)
{
    if (result.failed()) throw std::runtime_error(std::string("GPU frame decode: ") + what + ": " + result.message);
}

/// The thread's one boundary: `body` run, its throw the batch's failure, naming what failed.
template <class Body>
    requires std::invocable<Body&>
Iris::Result attempt (Body&& body) noexcept
{
    try {
        body();
        return Iris::Result::success();
    } catch (const std::exception& error) {
        return Iris::Result::failure(Iris::Domain::IRIS_SLIDE, SlideError::ENCODER_FAILED, error.what());
    }
}

/// A batch handed over: laid out by the worker, its codestreams valid until on_decoded is called.
struct Batch {
    Htj2k::FrameBatchLayout                    layout;
    std::vector<std::span<const std::uint8_t>> codestreams;   // the taken frames'
    FramesDecoded                              on_decoded;
};

/// A batch's device-local buffers (Iris-HTJ2K's FrameRun), and its upload and read-backs in host-coherent memory
/// (host-cached where the device offers it), grown to the batches it serves.
struct Run {
    Htj2k::FrameRun<Device>       buffers;
    std::optional<Device::Buffer> upload, rgb_host, status_host;
    std::shared_ptr<Batch>        batch;   // the one on the GPU; none while the run is free
    Ticket                        ticket = 0;
};

void grow (Device& on, std::optional<Device::Buffer>& buffer, std::uint32_t bytes, const char* what)
{
    if (buffer && buffer->bytes() >= bytes) return;
    buffer.reset();
    require(on.create_buffer({.bytes = std::max(bytes, Htj2k::WORD_BYTES), .memory = Htj2k::Memory::HOST_COHERENT}, buffer), what);
}

/// The decode's state and thread; the thread ends with it.
struct Decode {
    std::shared_ptr<Device>                   device;
    Htj2k::FrameStages<Device>                stages;
    std::vector<std::unique_ptr<Run>>         runs;      // grown on demand (take_run); a run's address stays put
    Iris::FIFO::Queue<std::shared_ptr<Batch>> handed;    // the workers' batches, for the thread
    std::atomic<std::uint64_t>                offered {0};   // batches handed over, and the stop: what the sleeping thread waits on
    std::atomic<bool>                         stopping {false};
    /// The thread's: the first failure of the device or of a batch's recording. Every batch after it fails with it, so
    /// no run whose commands were recorded in part, or that the GPU may still read, is used again.
    std::optional<Iris::Result>               lost;
    std::thread                               thread;    // last: it starts once the rest is made

    explicit Decode (std::shared_ptr<Device> made) : device(std::move(made))
    {
        require(Htj2k::make_frame_stages(*device, stages), "the stages");
        Ticket written = 0;
        require(device->submit(written), "the tables' submission");
        thread = std::thread([this] { run(); });
    }
    ~Decode ()
    {
        stopping.store(true);
        offered.fetch_add(1);
        offered.notify_one();
        thread.join();
    }

    void hand_over (std::shared_ptr<Batch> batch)
    {
        handed.push(std::move(batch));
        offered.fetch_add(1);
        offered.notify_one();
    }

    /// The lowest free run, or a new one when none is free and RUNS_MAX allows; none past it. Pre: the thread.
    Run* take_run ()
    {
        for (const std::unique_ptr<Run>& run : runs)
            if (!run->batch) return run.get();
        if (runs.size() >= RUNS_MAX) return nullptr;
        return runs.emplace_back(std::make_unique<Run>()).get();
    }

    void run () noexcept
    {
        std::deque<std::shared_ptr<Batch>> waiting;
        std::deque<Run*>                   in_flight;   // in the order submitted
        Iris::FIFO::Queue<std::shared_ptr<Batch>>::Consumer taken(handed);
        for (;;) {
            // Read first: a batch handed over after this is seen by the next pass, or wakes the sleep below.
            const std::uint64_t seen = offered.load();
            for (std::optional<std::shared_ptr<Batch>> batch = taken.pop(); batch.has_value(); batch = taken.pop()) waiting.push_back(std::move(*batch));
            if (lost.has_value()) {
                for (const std::shared_ptr<Batch>& batch : waiting) batch->on_decoded(*lost, {});
                waiting.clear();
            }
            while (!in_flight.empty() && device->is_complete(in_flight.front()->ticket)) {
                finish(*in_flight.front());
                in_flight.pop_front();
            }
            for (Run* free = waiting.empty() ? nullptr : take_run(); free != nullptr; free = waiting.empty() ? nullptr : take_run()) {
                std::shared_ptr<Batch> batch = std::move(waiting.front());
                waiting.pop_front();
                const Iris::Result started = attempt([this, free, &batch] { start(*free, batch); });
                if (started.failed()) {
                    lost = started;   // the run may hold commands recorded in part: it is not used again
                    batch->on_decoded(started, {});
                    break;
                }
                in_flight.push_back(free);
            }
            if (!in_flight.empty()) {
                bool complete = false;
                const Iris::Result waited = device->wait(in_flight.front()->ticket, WAIT_BOUND, complete);
                if (waited.succeeded()) continue;   // complete or not, the next pass takes what is done and what was handed over
                lost = waited;   // the device failed: no batch on it completes, and no run it may still read is reused
                for (Run* const run : in_flight) std::exchange(run->batch, nullptr)->on_decoded(waited, {});
                in_flight.clear();
                continue;
            }
            if (!waiting.empty()) continue;
            if (stopping.load()) return;
            offered.wait(seen);
        }
    }

    /// Records `batch` on `run` and submits it; throws naming what the device refused. Pre: the thread; `run` free.
    void start (Run& run, const std::shared_ptr<Batch>& batch)
    {
        Device& on = *device;
        const Htj2k::FrameBatchLayout& layout = batch->layout;
        Htj2k::FrameBufferSizes sizes;
        require(Htj2k::frame_buffer_sizes(layout, sizes), "the batch's buffer sizes");
        const auto rgb_bytes = static_cast<std::uint32_t>(layout.taken.size() * layout.width * layout.height * 3);
        require(Htj2k::grow_frame_run(on, run.buffers, layout), "the run's buffers");
        grow(on, run.upload, sizes.codestream + sizes.blocks, "the upload");
        grow(on, run.rgb_host, rgb_bytes, "the pixels' read-back");
        grow(on, run.status_host, sizes.status, "the statuses' read-back");
        // 1. The codestreams, each at its offset with its pad zeroed, then the blocks, written once into the upload.
        std::span<std::byte> upload;
        require(on.mapped(*run.upload, upload), "the upload's mapping");
        std::memset(upload.data(), 0, sizes.codestream);
        for (std::size_t at = 0; at < batch->codestreams.size(); ++at)
            std::memcpy(upload.data() + layout.offsets[at], batch->codestreams[at].data(), batch->codestreams[at].size());
        std::memcpy(upload.data() + sizes.codestream, layout.blocks.data(), sizes.blocks);
        // 2. Copied on the GPU into device-local memory, which the stages read many times; the stages; the read-backs.
        require(on.copy_buffer(*run.upload, 0, *run.buffers.codestream, 0, sizes.codestream), "the codestreams' copy");
        require(on.copy_buffer(*run.upload, sizes.codestream, *run.buffers.blocks, 0, sizes.blocks), "the blocks' copy");
        require(Htj2k::record_frames(on, stages, run.buffers, layout), "the stages");
        require(on.copy_buffer(*run.buffers.rgb, 0, *run.rgb_host, 0, rgb_bytes), "the pixels' read-back");
        require(on.copy_buffer(*run.buffers.status, 0, *run.status_host, 0, sizes.status), "the statuses' read-back");
        require(on.submit(run.ticket), "the submission");
        run.batch = batch;
    }

    /// A run's batch ended: each frame whose blocks all decoded copied out of the run's read-back, which the run's next
    /// batch reuses, into memory the caller then holds (the copy is this thread's, which nothing else waits on); then its
    /// completion, and the run free. Pre: the thread; the run's submission has completed.
    void finish (Run& run) noexcept
    {
        const std::shared_ptr<Batch> batch = std::exchange(run.batch, nullptr);
        DecodedFrames decoded;
        const Iris::Result read = attempt([this, &run, &batch, &decoded] {
            std::span<const std::byte> pixels, statuses;
            require(device->mapped(*run.rgb_host, pixels), "the pixels' read-back");
            require(device->mapped(*run.status_host, statuses), "the statuses' read-back");
            const auto rgb_bytes = std::size_t {batch->layout.taken.size()} * batch->layout.width * batch->layout.height * 3;
            auto held = std::make_shared<std::vector<std::uint8_t>>(reinterpret_cast<const std::uint8_t*>(pixels.data()),
                                                                    reinterpret_cast<const std::uint8_t*>(pixels.data()) + rgb_bytes);
            const std::span<const std::uint32_t> words(reinterpret_cast<const std::uint32_t*>(statuses.data()), statuses.size() / sizeof(std::uint32_t));
            require(Htj2k::decoded_frames(batch->layout, words, *held, decoded.frames), "the frames' outcomes");
            decoded.holder = std::move(held);
        });
        if (read.failed()) decoded = {};
        batch->on_decoded(read, std::move(decoded));
    }
};
} // namespace

FrameDecoder gpu_frame_decoder (std::shared_ptr<GpuDevice_t> device)
{
    if (!device) throw std::invalid_argument("GPU frame decode: no device");
    auto decode = std::make_shared<Decode>(std::move(device));
    const auto handover = [decode](const FrameBatch& batch, FramesDecoded on_decoded) {
        if (batch.codestreams.size() > FRAMES_MAX)
            throw std::invalid_argument("an HTJ2K batch of " + std::to_string(batch.codestreams.size()) + " frames; at most " + std::to_string(FRAMES_MAX));
        // Laid out here, on the worker (tier 2 is the CPU's); a frame the stages do not take is left to the CPU.
        auto handed = std::make_shared<Batch>();
        handed->layout.width = batch.columns;
        handed->layout.height = batch.rows;
        handed->on_decoded = std::move(on_decoded);
        require(Htj2k::take_frames(handed->layout, batch.codestreams, PLANE_BYTES_MAX, handed->codestreams), "the batch's layout");
        if (handed->codestreams.empty()) {
            handed->on_decoded(Iris::Result::success(), {});
            return;
        }
        decode->hand_over(std::move(handed));
    };
    return {.decode = handover, .frames_max = FRAMES_MAX};
}
} // namespace IrisSlide
