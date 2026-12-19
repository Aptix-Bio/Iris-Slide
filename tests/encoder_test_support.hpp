// Copyright (c) 2026 Aptix Bio
//
// What the encoder's tests share (EncoderRewrite_24, Av1TileEncode_27): a scratch folder removed
// with everything in it, the wait for an encode to leave ACTIVE, and the tile encodings
// Iris-Slide does not read (BlockReadsRemoved_31.2).
#ifndef IrisSlideTestEncoderSupport_hpp
#define IrisSlideTestEncoderSupport_hpp
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>

#include <catch2/catch_test_macros.hpp>

#include "IrisSlideCore.hpp"
#include "IrisSlideEncode.hpp"

namespace encoder_test {
// RTM Decode_13
/// Tile encodings Iris-Slide does not read, each its raw value through a named constant, so a test
/// of their refusal compiles whether or not Iris::Encoding names the value: 4 and 5 held IFE's two
/// GPU block encodings, which leave IFE by the decision of 2026-11-28 that no file stores one, and
/// all three are undefined in IFE's tile_encodings, as every value it does not list is (decided
/// 2026-11-29), an invalid encoding.
constexpr auto FORMER_BLOCK_ENCODING_4 = static_cast<IrisSlide::Encoding>(4);
constexpr auto FORMER_BLOCK_ENCODING_5 = static_cast<IrisSlide::Encoding>(5);
constexpr auto UNDEFINED_ENCODING_6    = static_cast<IrisSlide::Encoding>(6);
constexpr std::array<IrisSlide::Encoding, 3> UNREAD_ENCODINGS {FORMER_BLOCK_ENCODING_4, FORMER_BLOCK_ENCODING_5,
                                                               UNDEFINED_ENCODING_6};
/// How a refusal names @p encoding, an encoding Iris-Slide does not read: by its value.
inline std::string unread_encoding_name(IrisSlide::Encoding encoding)
{
    return "tile encoding " + std::to_string(static_cast<int>(encoding));
}

/// The PSNR a peak of 255 gives at @p squared_error summed over @p samples, and IDENTICAL_DB when
/// they are equal, so the tests that compare decoded pixels share one formula (DecodeGoldens_30).
constexpr double IDENTICAL_DB = 99.0;
inline double psnr_db(double squared_error, double samples)
{
    constexpr double PEAK = 255.0;
    return squared_error == 0 ? IDENTICAL_DB : 10.0 * std::log10(PEAK * PEAK * samples / squared_error);
}

/// FNV-1a's 64-bit offset basis and prime (Fowler, Noll and Vo), a test's fingerprint of pinned bytes.
constexpr std::uint64_t FNV1A_OFFSET_BASIS = 0xCBF29CE484222325ULL;
constexpr std::uint64_t FNV1A_PRIME        = 0x100000001B3ULL;

/// FNV-1a of @p bytes, continuing from @p hash, so a run of spans hashes as their concatenation.
inline std::uint64_t fnv1a(std::span<const std::uint8_t> bytes, std::uint64_t hash = FNV1A_OFFSET_BASIS)
{
    for (const std::uint8_t byte : bytes) hash = (hash ^ byte) * FNV1A_PRIME;
    return hash;
}

/// How often a test reads an encoder's progress.
constexpr auto POLL = std::chrono::milliseconds(20);

/// A folder of its own under the temporary directory, named for @p kind, removed with everything in it
/// when the test leaves, a failed REQUIRE included.
struct ScratchFolder {
    std::filesystem::path path;
    explicit ScratchFolder(std::string_view kind = "encoder")
    {
        path = std::filesystem::temp_directory_path() /
               ("IrisSlideTest_" + std::string(kind) + "_" + std::to_string(std::random_device{}()));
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
