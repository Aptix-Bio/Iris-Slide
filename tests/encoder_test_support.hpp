// What the encoder's tests share (EncoderRewrite_24, Av1TileEncode_27): a scratch folder removed
// with everything in it, and the wait for an encode to leave ACTIVE.
#ifndef IrisSlideTestEncoderSupport_hpp
#define IrisSlideTestEncoderSupport_hpp
#include <chrono>
#include <cmath>
#include <filesystem>
#include <random>
#include <string>
#include <system_error>
#include <thread>

#include <catch2/catch_test_macros.hpp>

#include "IrisSlideCore.hpp"

namespace encoder_test {
/// The PSNR a peak of 255 gives at @p squared_error summed over @p samples, and IDENTICAL_DB when
/// they are equal, so the tests that compare decoded pixels share one formula (DecodeGoldens_30).
constexpr double IDENTICAL_DB = 99.0;
inline double psnr_db(double squared_error, double samples)
{
    constexpr double PEAK = 255.0;
    return squared_error == 0 ? IDENTICAL_DB : 10.0 * std::log10(PEAK * PEAK * samples / squared_error);
}

/// How often a test reads an encoder's progress.
constexpr auto POLL = std::chrono::milliseconds(20);

/// A folder of its own under the temporary directory, removed with everything in it when the
/// test leaves, a failed REQUIRE included.
struct ScratchFolder {
    std::filesystem::path path;
    ScratchFolder()
    {
        path = std::filesystem::temp_directory_path() / ("IrisSlideTest_encoder_" + std::to_string(std::random_device{}()));
        std::filesystem::create_directories(path);
    }
    ScratchFolder(const ScratchFolder&) = delete;
    ScratchFolder& operator=(const ScratchFolder&) = delete;
    ~ScratchFolder() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
};

/// Waits for @p encoder to leave ACTIVE and returns its last progress.
inline IrisSlide::EncoderProgress wait_for(const IrisSlide::Encoder& encoder)
{
    IrisSlide::EncoderProgress progress;
    do {
        std::this_thread::sleep_for(POLL);
        REQUIRE(IrisSlide::encoder_progress(encoder, progress).succeeded());
    } while (progress.state == IrisSlide::EncoderState::ACTIVE);
    return progress;
}
} // namespace encoder_test
#endif /* IrisSlideTestEncoderSupport_hpp */
