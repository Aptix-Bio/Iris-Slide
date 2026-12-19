// Copyright (c) 2026 Aptix Bio
//
//
//  IrisSlideEncode.hpp
//  Iris
//
//  RTM Api_12 (EncoderApiHome_47.18, decided 2026-12-14 by the maintainer; Iris-Headers' pull request that moved the encoder's API): the encoder's public surface, Iris-Slide's
//  own, moved here from Iris-Headers' IrisSlideTypes.hpp and IrisSlideCore.hpp with the same names in namespace
//  IrisSlide, so a caller's code does not change: what to encode (EncoderDesc), the encoder (Encoder), its progress,
//  and the calls that make, start, follow and stop it. Only Iris-Slide defines it. The cipher's overload of
//  create_encoder is in IrisSlideEncoderCipher.hpp, which includes this.
//
#ifndef IrisSlideEncode_hpp
#define IrisSlideEncode_hpp
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <thread>

#include "IrisSlideCore.hpp"

namespace IrisSlide {
// RTM Api_12
/**
 * @brief Encodes one whole-slide image, a DICOM whole-slide instance, as an Iris file (IFE),
 * on the worker threads its EncoderDesc names.
 *
 * Made by create_encoder from an EncoderDesc, dispatched once, followed with encoder_progress.
 */
using       Encoder         = std::shared_ptr<class Encoder_t>;

/// Encoding quality [0-100]: JPEG quality for JPEG tiles and images, and the
/// encoder's quality scale for AV1 tiles and AVIF associated images
using               Quality                 = uint16_t;
constexpr Quality   QUALITY_DEFAULT         = 90;
/// The quality that asks the encoder for its own (decided 2026-12-12): an encode's tile quality is the encoder's
/// tuning, so EncoderDesc names none. 0 is outside every encoding's range, so no caller means it as a quality.
constexpr Quality   QUALITY_ENCODER_DEFAULT = 0;

/// Available Chroma-Subsampling options. More information at:
/// https://en.wikipedia.org/wiki/Chroma_subsampling
enum IRIS_EXPORT Subsampling : uint8_t {
    SUBSAMPLE_444, // Lossless
    SUBSAMPLE_422,
    SUBSAMPLE_420,
    SUBSAMPLE_DEFAULT                       = SUBSAMPLE_422,
};

// RTM Api_12
/// The scale between an encode's written layers when the caller names none (decided 2026-11-27).
constexpr std::uint32_t LAYER_STEP_DEFAULT  = 2;
/// The memory budget that asks the encoder for its own default, half of the machine's physical
/// memory, held lower while the system reports memory pressure (decided 2026-11-27): the encoder
/// reads the machine, so the header names no size.
constexpr std::uint64_t MEMORY_BUDGET_DEFAULT = 0;
/// How hard the encoder works on each tile, from EFFORT_MIN, the fastest, to EFFORT_MAX, the
/// slowest and smallest at the same quality (decided 2026-11-27). An encoding
/// with a speed setting (AV1) takes the whole range; one without (JPEG) takes EFFORT_MIN alone.
using               Effort                  = std::uint8_t;
constexpr Effort    EFFORT_MIN              = 0;
constexpr Effort    EFFORT_MAX              = 6;
constexpr Effort    EFFORT_DEFAULT          = EFFORT_MIN;

// RTM Api_12
/// The order an encode writes its tiles into the file (CompletionOrder_47.24, decided 2026-12-13). ROW_ORDER writes each
/// layer's rows in the encoder's schedule, so a slide is the same bytes every run and a row of tiles is one range of the
/// file, which a reader fetching from a bucket store reads in one request; COMPLETION_ORDER writes each tile as soon as it
/// is made, for an encode the write limits. Both write the same tiles.
enum class TileWriteOrder : std::uint8_t {
    ROW_ORDER,
    COMPLETION_ORDER,
};

// RTM Encode_35 (EncodeTiers_47.11, decided 2026-12-14 by the maintainer)
/// Where an encode of one-plane AV1 tiles from a source stored as frames makes its tiles. FIRST_THAT_STARTS, the
/// default, takes the fastest the build carries that starts on the machine: the parent build's device, then Vulkan
/// video on the open build's device, then the CPU; the encode's log names the tier taken, and why a faster one was not.
/// PARENT, VULKAN and CPU ask for one: create_encoder refuses, by name, a tier the build does not carry or one that does
/// not apply to the encode (PARENT or VULKAN for JPEG tiles, a Z-stack or a source not stored as frames). PARENT asked
/// for that cannot start on the machine leaves the encode on the CPU, the reason in the log; VULKAN asked for that
/// cannot start fails the encode naming the reason (ARCHITECTURE D49).
enum class EncodeTier : std::uint8_t {
    FIRST_THAT_STARTS,
    PARENT,
    CPU,
    VULKAN,   // added 2026-12-17 after CPU, so no earlier value is renumbered
};

// RTM Api_12
/// What to encode, where and how (decided 2026-11-27): the encoder reads
/// the slide at `source`, derives every lower layer by a 2x bicubic reduction, and writes
/// <source stem>.<encoding>.iris into `destination`. Made into an Encoder by create_encoder.
/// The tile encoding, its quality and its subsampling are the encoder's tuning (decided 2026-12-12), so each is left
/// unset here, a value that asks the encoder for its own, as MEMORY_BUDGET_DEFAULT does for the budget: the encoder
/// states its defaults, and a caller that names one keeps it.
struct IRIS_EXPORT EncoderDesc {
    std::filesystem::path source;                         ///< the slide: a DICOM whole-slide instance (JPEG, JPEG 2000 or HTJ2K frames)
    std::filesystem::path destination;                    ///< the folder the .iris file is written to
    Encoding        encoding      = TILE_ENCODING_UNDEFINED;   ///< the IFE tile encoding written; TILE_ENCODING_UNDEFINED asks the encoder for its own
    Quality         quality       = QUALITY_ENCODER_DEFAULT;   ///< tile quality, 1-100; QUALITY_ENCODER_DEFAULT asks the encoder for its own
    std::optional<Subsampling> subsampling;               ///< chroma subsampling; empty asks the encoder for its encoding's own. AV1 tiles are 4:2:0 alone, and the encoder refuses another
    std::uint64_t   memory_budget = MEMORY_BUDGET_DEFAULT;   ///< the most held at once; MEMORY_BUDGET_DEFAULT is half of physical memory, less under memory pressure
    std::uint32_t   concurrency   = std::max(1u, std::thread::hardware_concurrency());   ///< worker threads, at least 1
    /// The scale between written layers: 2, 4, 8 ... Layers are derived 2x at a time and every
    /// log2(layer_step)-th is written, down to one that fits one tile.
    std::uint32_t   layer_step    = LAYER_STEP_DEFAULT;
    Effort          effort        = EFFORT_DEFAULT;       ///< EFFORT_MIN (fastest) to EFFORT_MAX (smallest)
    TileWriteOrder  write_order   = TileWriteOrder::ROW_ORDER;   ///< the tiles in row order, or as each is made
    EncodeTier      tier          = EncodeTier::FIRST_THAT_STARTS;   ///< where one-plane AV1 tiles are made (RTM Encode_35)
    /// The slide's attribute pairs as the caller states them: key text, value text, their format
    /// and that format's version, written as the slide's one attributes block. The encoder checks
    /// only what IFE requires of the bytes (ASCII keys, UTF-8 values, sizes). Empty attributes
    /// (the default, METADATA_UNDEFINED) write no attributes block; pairs given must be METADATA_I2S
    /// at a version above 0, and other pairs are refused naming them. Whether a key belongs to I2S
    /// is I2S's check. Nothing is read from the source's own attributes.
    Attributes      attributes;
};

// RTM Api_12
/// An encoder is used once: dispatched from READY, it ends DONE, FAILED or INTERRUPTED.
enum class EncoderState : std::uint8_t {
    READY,
    ACTIVE,
    DONE,
    FAILED,
    INTERRUPTED,
};

// RTM Api_12
/// A snapshot of an encode (encoder_progress).
struct IRIS_EXPORT EncoderProgress {
    EncoderState          state               = EncoderState::READY;
    float                 fraction            = 0.f;   ///< tiles written over tiles in the file
    std::filesystem::path file;                        ///< the .iris file it writes
    std::string           error;                       ///< why it FAILED, naming the offending value
    std::uint64_t         resident_bytes      = 0;     ///< tile bytes held now
    std::uint64_t         peak_resident_bytes = 0;     ///< the most ever held
    std::uint64_t         memory_budget       = 0;     ///< the budget it keeps to
};

//  ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~ //
//      Slide Encoder                                                       //
//  ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~ //
// RTM Api_12
/// An encoder for desc.source, written through @p encoder. Refuses, naming the value: a source no
/// source kind reads, an encoding the encoder does not write, a quality outside 1-100, a destination
/// that is not a folder, a layer step that is not a power of two from 2, a memory budget below the
/// slide's smallest working set, and attributes IFE cannot hold or that are not METADATA_I2S.
IRIS_EXPORT Result create_encoder           (const EncoderDesc& desc, Encoder& encoder) noexcept;

/// Starts the encode on the encoder's own threads and returns. Refuses an encoder that is not READY.
IRIS_EXPORT Result dispatch_encoder         (const Encoder&) noexcept;

/// A snapshot of the encode.
IRIS_EXPORT Result encoder_progress         (const Encoder&, EncoderProgress& progress) noexcept;

/// Stops an ACTIVE encode; it ends INTERRUPTED and leaves no file.
IRIS_EXPORT Result interrupt_encoder        (const Encoder&) noexcept;

/// The file name an encode of @p source in @p encoding writes, <source stem>.<encoding>.iris.
IRIS_EXPORT Result encoder_output_name      (const std::filesystem::path& source, Encoding encoding,
                                             std::string& name) noexcept;
} // namespace IrisSlide
#endif /* IrisSlideEncode_hpp */
