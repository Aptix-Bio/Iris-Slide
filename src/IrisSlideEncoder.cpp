// Copyright (c) 2025 Iris Developers, 2026 Aptix Bio
//
//
//  IrisSlideEncoder.cpp
//  Iris
//
//  The encoder (ARCHITECTURE D14), rebuilt from scratch and cut over 2026-11-27.
//
//  An encode runs in two parts, each a chain of tasks on the encoder's thread pool (Iris::Async)
//  in which every task queues the next once its last input is ready, so no thread waits:
//
//  1. The cipher (D33 to D37), when the slide has a model: candidate tiles scored for tissue
//     (score_candidates), the best chosen, compressed and decoded as a viewer decodes them
//     (prepare_sample), the model trained on them (train_model), its inference run over them
//     (infer_samples) and the codebook fitted to what it leaves (fit_codebook).
//  2. The pyramid. Every base row of the source is started in order (start_base_row), one task a
//     tile (base_tile_task). That task reads its tile, encodes it, and then makes, inline on the
//     same worker, each tile of the layers above whose window of tiles below is now complete
//     (make_tile), so the pyramid is built tile by tile, and a tile's pixels are freed the moment
//     no tile still needs them (let_go_of_pixels; D26, amended 2026-12-12). A finest-layer tile's
//     scores, and its cipher indices, are made on the side (score_finest_tile, finish_finest_tile).
//
//  The task that makes a row's last tile marks the row done and calls advance(), which writes done
//  rows to IFE's Builder in a fixed schedule order, so the slide is the same bytes every run (D24),
//  and starts the base rows the slide's working set and memory budget admit (D26); once every row
//  is written and every finest tile scored, it seals the slide (finish). advance() is claimed by one
//  thread at a time with an atomic flag; a thread that finds it claimed leaves a request and moves
//  on, and the claimant runs again for it (claim and move on, the style guide's Control flow), so
//  nothing on the encode's path waits.
//
#include "IrisSlideEncoder.hpp"

#include <algorithm>
#include <array>
#include <span>
#include <bit>
#include <chrono>
#include <cmath>
#include <concepts>
#include <atomic>
#include <limits>
#include <string_view>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <stdexcept>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#if defined(__APPLE__)
#include <sys/sysctl.h>
#elif defined(_WIN32)
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "IrisSlidePriv.hpp"
#include "IFE_Builder.hpp"
#include "IrisSlideReduce.hpp"
#include "IrisSlideRetile.hpp"
#include "IrisSlideEncoderOptions.hpp"
#include "IrisSlideAv1Decode.hpp"
#include "IrisSlideAv1Tiles.hpp"
#include "IrisSlideCipherAppend.hpp"
#include "IrisSlideEncoderFit.hpp"
#include "IrisSlideDeviceHooks.hpp"
#if IRIS_SLIDE_VIDEO_EXT
#include "video-ext/IrisSlideVideoAv1Tiles.hpp"
#include "video-ext/IrisSlideVideoDevice.hpp"
#endif
#include "IrisSlideFidelity.hpp"
#include "IrisSlideModel.hpp"
#if IRIS_SLIDE_ONNX_RUNTIME
#include "IrisSlideModelValidation.hpp"
#include "IrisSlideOnnx.hpp"
#endif

namespace IrisSlide {
namespace {
/// RTM Encode_35: one block of memory holding RGB24 tiles (every focal plane of a tile back to back), in fixed slots
/// each claimed by one compare-and-swap (style guide, claim and move on), in host memory, on the tiers below a parent
/// build's device.
class TileArena {
public:
    /// Each slot starts on a multiple of SLOT_ALIGNMENT bytes, a whole number of cache lines, so two workers writing
    /// neighboring slots at once never share a line.
    static constexpr std::size_t SLOT_ALIGNMENT = 256;
    /// @p bytes rounded up to a whole number of SLOT_ALIGNMENT.
    static constexpr std::size_t slot_bytes_of (std::size_t bytes) noexcept { return (bytes + SLOT_ALIGNMENT - 1) / SLOT_ALIGNMENT * SLOT_ALIGNMENT; }
    TileArena (std::span<std::uint8_t> memory, std::size_t slot_bytes) :
    _memory(memory), _slot_bytes(slot_bytes), _slots(static_cast<std::uint32_t>(memory.size() / slot_bytes)),
    _states(std::make_unique<std::atomic<SlotState>[]>(_slots)) {}
    std::uint32_t slots () const noexcept { return _slots; }
    std::size_t offset (std::uint32_t slot) const noexcept { return std::size_t{slot} * _slot_bytes; }
    std::span<std::uint8_t> at (std::uint32_t slot) const noexcept { return _memory.subspan(offset(slot), _slot_bytes); }
    /// A free slot, claimed: one pass from a moving start; throws when every slot is held (the arena is sized for the
    /// rows the budget admits, so that is a sizing fault, said loudly).
    std::uint32_t claim ()
    {
        const std::uint32_t start = _next.fetch_add(1, std::memory_order_relaxed);
        for (std::uint32_t i = 0; i < _slots; ++i) {
            const std::uint32_t slot = (start + i) % _slots;
            SlotState free = SlotState::FREE;
            const bool is_claimed = _states[slot].load(std::memory_order_relaxed) == SlotState::FREE &&
                                    _states[slot].compare_exchange_strong(free, SlotState::HELD, std::memory_order_acquire, std::memory_order_relaxed);
            if (is_claimed) return slot;
        }
        throw std::runtime_error("the tile arena's " + std::to_string(_slots) + " slots are all held");
    }
    void release (std::uint32_t slot) noexcept { _states[slot].store(SlotState::FREE, std::memory_order_release); }
private:
    /// A slot's state: free to claim, or held by the tile that claimed it until it is released.
    enum class SlotState : std::uint8_t { FREE, HELD };
    std::span<std::uint8_t> _memory;
    std::size_t _slot_bytes;
    std::uint32_t _slots;
    std::unique_ptr<std::atomic<SlotState>[]> _states;
    std::atomic<std::uint32_t> _next {0};
};
constexpr std::uint32_t NO_SLOT = ~0u;
constexpr std::uint32_t NO_SAMPLE = ~0u;
/// RTM Encode_34: the first name of a sample's tile on the device, past every base tile's (its index in its layer).
constexpr std::uint32_t SAMPLE_TILES = 0x80000000u;

/// The share of a parent's device's slots the admission counts as room, in tenths, DEVICE_SLOTS_ADMITTED_TENTHS / TENTHS:
/// the rest is kept for the tiles a base row admitted claims later (EncodeTiers_47.11).
constexpr std::uint64_t TENTHS = 10;
constexpr std::uint64_t DEVICE_SLOTS_ADMITTED_TENTHS = 9;
/// The base rows of RGB24 tiles the arena holds on the tiers below a parent's device: more than the rows the memory
/// budget admits at once on the machines measured (2026-12-13), so a claim never finds the arena full.
constexpr std::size_t ARENA_ROWS = 24;
/// The default budget is this fraction of physical memory: a half (D26, amending Q20's quarter, 2026-11-27).
constexpr std::uint64_t BUDGET_DIVISOR = 2;
/// A tile above the base reads a window of up to 4 rows of the layer below (window_below); with the
/// row being made, 5 rows of each layer is the smallest working set an encode can progress in.
constexpr std::uint64_t ROWS_HELD = 5;

/// The machine's physical memory; throws naming the system call that could not say, so the
/// default budget is never silently 0.
std::uint64_t physical_memory ()
{
#if defined(__APPLE__)
    std::uint64_t bytes = 0;
    std::size_t bytes_size = sizeof(bytes);
    const bool is_read = sysctlbyname("hw.memsize", &bytes, &bytes_size, nullptr, 0) == 0 && bytes > 0;
    if (!is_read) throw std::runtime_error("sysctlbyname(hw.memsize) gave no physical memory size; pass a memory budget");
    return bytes;
#elif defined(_WIN32)
    MEMORYSTATUSEX status {};
    status.dwLength = sizeof(status);
    const bool is_read = GlobalMemoryStatusEx(&status) && status.ullTotalPhys > 0;
    if (!is_read) throw std::runtime_error("GlobalMemoryStatusEx gave no physical memory size (error " +
                                           std::to_string(GetLastError()) + "); pass a memory budget");
    return status.ullTotalPhys;
#else
    const long page_count = sysconf(_SC_PHYS_PAGES), page_bytes = sysconf(_SC_PAGE_SIZE);
    const bool is_read = page_count > 0 && page_bytes > 0;
    if (!is_read) throw std::runtime_error("sysconf gave " + std::to_string(page_count) + " pages of " + std::to_string(page_bytes) +
                                           " bytes; pass a memory budget");
    return std::uint64_t(page_count) * std::uint64_t(page_bytes);
#endif
}

/// Whether this encoder writes @p encoding (a row of ENCODING_NAMES).
bool is_written_encoding (Encoding encoding) noexcept
{
    return std::any_of(ENCODING_NAMES.begin(), ENCODING_NAMES.end(),
                       [encoding](const EncodingName& row) { return row.encoding == encoding; });
}
/// <source stem>.<encoding word>.iris; throws naming an encoding this encoder does not write.
std::string output_file_name (const std::filesystem::path& source, Encoding encoding)
{
    if (!is_written_encoding(encoding))
        throw std::runtime_error("the encoder does not write " + tile_encoding_name(encoding));
    return source.stem().string() + "." + std::string(encoding_word(encoding)) + ".iris";
}

/// The encoder's one way out for pixels: a 256-pixel RGBA8 tile, its @p planes focal planes back
/// to back in Z order, compressed in the IFE tile encoding the file declares. An encoding is one
/// case here (JPEG: libjpeg-turbo through the codec context, one plane; AV1: libaom, every plane
/// in Z order, IrisSlideAv1Tiles.hpp).
Buffer compress_tile (const Context& context, Encoding encoding, std::span<const std::uint8_t> rgba,
                      std::uint32_t planes, Quality quality, Subsampling subsampling, Effort effort)
{
    switch (encoding) {
        case TILE_ENCODING_JPEG:
            return context->compress_tile({// The codec only reads the pixels; the buffer wrapper takes a mutable pointer.
                                           .pixelArray  = Iris::Wrap_weak_buffer_fom_data(const_cast<std::uint8_t*>(rgba.data()), rgba.size()),
                                           .format      = Iris::FORMAT_R8G8B8A8,
                                           .encoding    = encoding,
                                           .quality     = quality,
                                           .subsampling = subsampling});
        case TILE_ENCODING_AV1: {
            // RTM Encode_13: the planes in Z order, the first plane the key frame (Q24, resolved 2026-11-27).
            std::vector<std::span<const std::uint8_t>> planes_in_z_order;
            for (std::uint32_t plane = 0; plane < planes; ++plane)
                planes_in_z_order.push_back(rgba.subspan(plane * TILE_BYTES, TILE_BYTES));
            const std::vector<std::uint8_t> stream = encode_av1_tile(planes_in_z_order, quality, effort);
            return Iris::Copy_strong_buffer_from_data(stream.data(), stream.size());
        }
        // RTM Decode_13: encodings the encoder does not write, refused below with any value
        // Iris::Encoding does not declare, which is named by its value.
        case TILE_ENCODING_UNDEFINED:
        case TILE_ENCODING_IRIS:
            break;
    }
    throw std::runtime_error("the encoder does not write " + tile_encoding_name(encoding));
}

// RTM Identity_07
// D10 (decided 2026-11-25): the caller's I2S attributes are refused before anything is opened when
// IFE's attribute blocks cannot hold them. The well-formed UTF-8 sequences of RFC 3629 section 4,
// one row per lead-byte range: the sequence's length and the range its second byte must fall in;
// the second-byte ranges exclude overlong forms, UTF-16 surrogates and code points past U+10FFFF.
struct Utf8Lead {
    std::uint8_t first, last, length, second_low, second_high;
};
constexpr std::uint8_t UTF8_CONTINUATION_LOW  = 0x80;
constexpr std::uint8_t UTF8_CONTINUATION_HIGH = 0xBF;
constexpr std::array<Utf8Lead, 9> UTF8_LEADS {{
    {0x00, 0x7F, 1, 0x00, 0x00}, {0xC2, 0xDF, 2, 0x80, 0xBF}, {0xE0, 0xE0, 3, 0xA0, 0xBF},
    {0xE1, 0xEC, 3, 0x80, 0xBF}, {0xED, 0xED, 3, 0x80, 0x9F}, {0xEE, 0xEF, 3, 0x80, 0xBF},
    {0xF0, 0xF0, 4, 0x90, 0xBF}, {0xF1, 0xF3, 4, 0x80, 0xBF}, {0xF4, 0xF4, 4, 0x80, 0x8F},
}};
constexpr unsigned char ASCII_LAST = 0x7F;
/// The offset of the first byte that begins no well-formed UTF-8 sequence, or npos.
std::size_t first_invalid_utf8 (std::u8string_view text)
{
    for (std::size_t sequence_start = 0; sequence_start < text.size();) {
        const auto lead_byte = static_cast<std::uint8_t>(text[sequence_start]);
        const auto lead = std::find_if(UTF8_LEADS.begin(), UTF8_LEADS.end(),
                                       [lead_byte](const Utf8Lead& range) { return lead_byte >= range.first && lead_byte <= range.last; });
        if (lead == UTF8_LEADS.end() || text.size() - sequence_start < lead->length) return sequence_start;
        // Each byte after the lead: the second within the lead's own range, the rest any continuation byte.
        for (std::size_t position = 1; position < lead->length; ++position) {
            const auto byte = static_cast<std::uint8_t>(text[sequence_start + position]);
            const auto low  = position == 1 ? lead->second_low  : UTF8_CONTINUATION_LOW;
            const auto high = position == 1 ? lead->second_high : UTF8_CONTINUATION_HIGH;
            if (byte < low || byte > high) return sequence_start;
        }
        sequence_start += lead->length;
    }
    return std::u8string_view::npos;
}
/// The enumerator's name of @p type, or its value for one MetadataType does not declare.
std::string metadata_type_name (MetadataType type)
{
    switch (type) {
        case METADATA_UNDEFINED: return "METADATA_UNDEFINED";
        case METADATA_I2S:       return "METADATA_I2S";
        case METADATA_DICOM:     return "METADATA_DICOM";
        case METADATA_FREE_TEXT: return "METADATA_FREE_TEXT";
    }
    return "metadata type " + std::to_string(static_cast<int>(type));
}
/// Refuses, naming the pair, what IFE's attribute blocks cannot hold (ife-attribute-sizes: a
/// 16-bit KEY_SIZE; ife-attribute-bytes: ASCII keys, UTF-8 values, a 32-bit COUNT of every key and
/// value byte), a format other than METADATA_I2S (D2), and version 0, an unversioned I2S claim.
/// Whether a key belongs to I2S is I2S's check.
void check_attributes (const Attributes& attributes)
{
    if (attributes.empty()) return;
    if (attributes.type != METADATA_I2S)
        throw std::runtime_error("the encoder refused the caller's attributes declared " + metadata_type_name(attributes.type) +
                                 ": a caller's pairs are written only as METADATA_I2S");
    if (attributes.version == 0)
        throw std::runtime_error("the encoder refused the caller's METADATA_I2S attributes at version 0: "
                                 "an I2S claim names the I2S version its pairs conform to");
    std::uint64_t key_and_value_bytes = 0;
    for (const auto& [key, value] : attributes) {
        const auto first_non_ascii = std::find_if(key.begin(), key.end(), [](char c) { return static_cast<unsigned char>(c) > ASCII_LAST; });
        if (first_non_ascii != key.end())
            throw std::runtime_error("the encoder refused the attribute key \"" + key + "\": byte " +
                                     std::to_string(first_non_ascii - key.begin()) + " is not ASCII");
        if (key.size() > std::numeric_limits<std::uint16_t>::max())
            throw std::runtime_error("the encoder refused the attribute key \"" + key + "\": " +
                                     std::to_string(key.size()) + " bytes, past the 16-bit KEY_SIZE");
        const auto invalid_offset = first_invalid_utf8(value);
        if (invalid_offset != std::u8string_view::npos)
            throw std::runtime_error("the encoder refused the value of attribute key \"" + key + "\": byte " +
                                     std::to_string(invalid_offset) + " begins no UTF-8 sequence");
        key_and_value_bytes += key.size() + value.size();
    }
    if (key_and_value_bytes > std::numeric_limits<std::uint32_t>::max())
        throw std::runtime_error("the encoder refused the caller's attributes: " + std::to_string(key_and_value_bytes) +
                                 " key and value bytes, past ATTRIBUTE_BYTES' 32-bit COUNT");
}

/// The encoder's phase. SEALING is the end of an encode: the file's structure is written and
/// it is renamed into place, which an interrupt cannot stop halfway. Callers see it as ACTIVE.
enum class Phase : std::uint8_t { READY, ACTIVE, SEALING, DONE, FAILED, INTERRUPTED };
EncoderState public_state (Phase phase) noexcept
{
    switch (phase) {
        case Phase::READY:       return EncoderState::READY;
        case Phase::ACTIVE:
        case Phase::SEALING:     return EncoderState::ACTIVE;
        case Phase::DONE:        return EncoderState::DONE;
        case Phase::FAILED:      return EncoderState::FAILED;
        case Phase::INTERRUPTED: return EncoderState::INTERRUPTED;
    }
    return EncoderState::FAILED;
}
const char* phase_name (Phase phase) noexcept
{
    switch (phase) {
        case Phase::READY:       return "READY";
        case Phase::ACTIVE:      return "ACTIVE";
        case Phase::SEALING:     return "SEALING";
        case Phase::DONE:        return "DONE";
        case Phase::FAILED:      return "FAILED";
        case Phase::INTERRUPTED: return "INTERRUPTED";
    }
    return "an unknown phase";
}
/// The longest failure message kept; a longer one is cut. Fixed, so recording a failure never allocates.
constexpr std::size_t ERROR_CAPACITY = 1024;

/// One row of one layer: its tiles' pixels, their compressed streams, and the two counts that drive the pyramid
/// tile by tile (FreedOnReduce_45.29, the maintainer's design of 2026-12-12):
/// - `sources_left`, for a row above the base: how many tiles of the layer below each tile's reduction still waits
///   for, its window of up to 4 x 4 (the 2 x 2 under it and the bicubic halo around them, window_below). The worker
///   that makes the last of them generates the tile at once, inline, as part of its own task.
/// - `holders`: who still needs each tile's pixels, the tile itself until it is encoded and each tile above whose
///   window reads it. Whichever lets go last frees them, the moment nothing needs them.
/// Streams are kept until written in schedule order, so a slide is the same bytes every run (D24); a stream is small
/// beside the pixels it was made from.
struct Row {
    /// WORKING marks a base row once it is started; a row above the base waits until its last tile is made.
    enum class Stage : std::uint8_t { WAITING, WORKING, DONE, WRITTEN };
    std::vector<std::vector<std::uint8_t>>  pixels;
    std::vector<Buffer>                     streams;
    std::vector<std::atomic<std::uint32_t>> sources_left;
    std::vector<std::atomic<std::uint32_t>> holders;
    std::vector<std::atomic<std::uint32_t>> frames_left;   // RTM Encode_13: a base tile's frames not yet written, + 1 for its row's start
    std::vector<std::uint32_t>              rgb_slots;     // RTM Encode_35: each base tile's RGB24 slot, NO_SLOT once let go
#if IRIS_SLIDE_VIDEO_EXT
    std::vector<std::atomic<bool>>          cpu_pixels;    // RTM Encode_42: a base tile some pixel of which the CPU wrote (beyond the slide, or a frame decoded on the CPU)
#endif
    std::vector<TileSlot>                   device_slots;  // RTM Encode_34: each tile's slot on the device, NO_TILE_SLOT once let go
    std::atomic<std::uint32_t>              tiles_to_make {0};   // the row's tiles not yet made; the last one made marks the row DONE
    std::atomic<Stage>                      stage {Stage::WAITING};
};
/// A tile of the pyramid: its layer (0 the source's), row and column.
struct TilePlace {
    std::uint32_t depth;
    std::uint32_t row;
    std::uint32_t column;
};
/// One layer of the 2x chain from the source down to a layer of one tile.
struct Layer {
    LayerSize         size;
    bool              is_written = true;   // false for a 2x layer a larger layer step reduces through and skips
    std::uint32_t     tiles_across = 0, tiles_down = 0;
    std::vector<Row>  rows;
};
/// A row in the write schedule: its layer, 0 the source's own and the highest resolution, and its row.
struct ScheduledRow {
    std::uint32_t depth;
    std::uint32_t row;
};
/// How many 2x reductions one layer step is: log2(step), or 0 when the step is not a power of two from 2.
std::uint32_t reductions_per_step (std::uint32_t step) noexcept
{
    return step >= 2 && (step & (step - 1)) == 0 ? static_cast<std::uint32_t>(std::countr_zero(step)) : 0;
}
/// Whether the layer at @p depth 2x reductions below the source ends the pyramid: it is written
/// and fits one tile.
bool is_last_layer (LayerSize size, std::uint32_t depth, std::uint32_t per_step) noexcept
{
    return depth % per_step == 0 && tiles_across(size) == 1 && tiles_down(size) == 1;
}

/// The first and last tile index of the layer below that the tile at @p index reads, along one axis: rows for a
/// tile's row, columns for its column. A tile's 2x reduction reads pixels 512·index - 3 to 512·index + 514 of the
/// layer below (the 2 x 2 tiles under it and the bicubic filter's halo), tiles 2·index - 1 to 2·index + 2, clamped to
/// the @p count_below tiles the layer below has along that axis.
std::pair<std::uint32_t, std::uint32_t> window_below (std::uint32_t index, std::uint32_t count_below) noexcept
{
    const std::uint32_t first = index == 0 ? 0 : 2 * index - 1;
    return {first, std::min(2 * index + 2, count_below - 1)};
}

/// RTM Encode_22: the encoder whose task this thread is running, or none. A task that lets go of a
/// caller's callback can drop the last handle to its own encoder, and an encoder must not end on its
/// own pool's thread, whose destructor joins that thread (the encoder's deleter, make_encoder).
thread_local const Encoder_t* t_encoder_of_task = nullptr;

/// t_encoder_of_task set for the scope of one task's body, and put back after it.
class EncoderTaskScope {
public:
    explicit EncoderTaskScope (const Encoder_t* encoder) noexcept : _previous_encoder(t_encoder_of_task) { t_encoder_of_task = encoder; }
    ~EncoderTaskScope () { t_encoder_of_task = _previous_encoder; }
    EncoderTaskScope (const EncoderTaskScope&) = delete;
    EncoderTaskScope& operator= (const EncoderTaskScope&) = delete;

private:
    const Encoder_t* _previous_encoder;
};
} // namespace

// RTM Encode_09, Encode_10, Encode_11, Encode_12, Concurrency_04
/// One encode of one source into one slide. The public calls (create_encoder, dispatch_encoder, encoder_progress,
/// interrupt_encoder) reach it through the boundary at the end of this file; everything else runs as tasks on its pool.
class Encoder_t {
public:
    Encoder_t (const EncoderDesc& desc, const EncoderCipher& cipher, std::unique_ptr<Source> source, std::uint64_t budget, PressureProbe probe);
    Encoder_t (const Encoder_t&) = delete;
    Encoder_t& operator= (const Encoder_t&) = delete;
    ~Encoder_t ();

    void dispatch ();
    EncoderProgress snapshot () const;
    void interrupt ();

private:
    // MARK: Building the layers and the schedule (the constructor's steps)
    /// The layers, the source's first, each the 2x reduction of the one before, every log2(layer step)-th written,
    /// until a written one fits one tile; each row's per-tile vectors sized and its counts set.
    void lay_out_layers ();
    /// The order rows are written in (D24): each base row, then every row above whose last input row is now made.
    void make_schedule ();
    /// Each tile above the base counts the tiles of its window below, and each of those counts it as a holder.
    void count_windows ();

    // MARK: The pyramid (FreedOnReduce_45.29)
    /// Claims the encode's progress for this thread and runs step() until no request is left (claim and move on).
    void advance () noexcept;
    /// One pass under advance()'s claim: writes the rows that are done, starts the base rows admitted, seals the slide
    /// once everything is written.
    void step ();
    /// The system's memory pressure, read again once MEMORY_PRESSURE_INTERVAL has passed (D26).
    void read_pressure () noexcept;
    /// Whether the next base row may start: there is one, and nothing is in flight or the working set has room for it.
    bool is_base_row_admitted () const noexcept;
    /// Starts base row @p base_row: charges it and issues a task a tile (base_tile_task).
    void start_base_row (std::uint32_t base_row);
    /// A base tile's task: makes it, then every tile above that it, or a tile it made, completes (FreedOnReduce_45.29).
    void base_tile_task (std::uint32_t row, std::uint32_t column) noexcept;
    // RTM Encode_13: each source frame decoded once and written into every base tile it overlaps.
    void prepare_base_row (std::uint32_t base_row);
    /// One frame decoded and written into each tile it overlaps.
    void frame_task (std::uint32_t frame_column, std::uint32_t frame_row) noexcept;
    /// RTM Encode_13, Encode_34: the rectangles frame (frame_column, frame_row) covers in the base tiles, each
    /// named by its tile's index in the base layer, row-major; none for a frame wholly beyond the slide.
    std::vector<FramePiece> pieces_of (std::uint32_t frame_column, std::uint32_t frame_row) const;
    /// One frame's tiles each counted one frame nearer whole; each it completes is made now, on this worker.
    void count_frame (std::uint32_t frame_column, std::uint32_t frame_row) noexcept;
    /// RTM Encode_34: frames written into the device's base tiles: a frame row's codestreams in batches, decoded on
    /// the device; or one frame's pixels, decoded here where the device did not take its codestream.
    struct FramesOnDevice;
    void write_frame_row (std::uint32_t frame_row) noexcept;
    /// Adds to @p batch each frame of its row in columns [@p first, @p end) that the source holds as a codestream; a frame it
    /// holds in another codec is decoded on the CPU, issued to write_frame_pixels for a parent's device and to frame_task
    /// otherwise. @p joined is scratch for a codestream stored in parts.
    void collect_frames (FramesOnDevice& batch, std::uint32_t first, std::uint32_t end, std::vector<std::uint8_t>& joined);
    void write_frame_pixels (std::uint32_t frame_column, std::uint32_t frame_row) noexcept;
    /// A batch handed to the device's tiles; under the completion guard's lock, its frames written, or the batch failed.
    void write_frames (const std::shared_ptr<FramesOnDevice>& batch);
    /// Under the completion guard's lock: a batch of a frame row's frames, from `first`, written, or the batch failed.
    void on_frames_written (const std::shared_ptr<FramesOnDevice>& batch, Result result, FramesWritten written) noexcept;
#if IRIS_SLIDE_VIDEO_EXT
    /// RTM Decode_17: a frame row's HTJ2K frames decoded on the vulkan tier's device into their tiles' arena slots, one
    /// batch a row; on_video_frames, on a worker, counts each frame the device decoded and decodes the rest on the CPU.
    void decode_frame_row_on_video (std::uint32_t frame_row) noexcept;
    /// A batch's outcome, handed from the tier's thread to a worker.
    struct VideoFramesDecoded {
        std::vector<bool> decoded;
        Iris::Result      result;
    };
    void on_video_frames (const FramesOnDevice& batch, const std::vector<bool>& decoded, const Iris::Result& result) noexcept;
#endif
    /// RTM Encode_34: a tile above the base reduced on the device from its window's slots; on_reduced goes on
    /// with it once it is made, as make_tile goes on with a tile reduced on the CPU.
    void reduce_on_device (const TilePlace& tile);
    void on_reduced (const TilePlace& tile, TileSlot slot) noexcept;
    /// What a tile's encode on the device hands back beside its stream: a sample's pixels, for training; a finest tile's
    /// scores, and its pixels too where its model or SSIM are scored here; an upper tile's stream alone.
    TileScore score_wanted (const TilePlace& tile, std::uint32_t sample) const noexcept;
    /// Whether a finest tile on the device is scored and picked there, holding its slot until its pick: no model, or a
    /// model whose codebook the device picks, and no SSIM, which is scored here.
    bool is_picked_on_device () const noexcept;
    /// A tile's encode: its stream; its decode (RGB8 of its in-focus plane) and squared error where the device made
    /// them, its decode alone where a sample was decoded on the CPU; its tissue-weighted error and, where its caller
    /// asked, its source, where the device's tiles scored it (DeviceTiles_47.8); the failure's text.
    struct Encoded {
        Buffer                         stream;
        std::vector<std::uint8_t>      decoded;
        std::optional<std::uint64_t>   squared;
        std::optional<Fidelity::Score> tissue;
        std::vector<std::uint8_t>      source;
        std::string                    error;
    };
    /// A written tile's RGBA @p pixels as RGB24 in an arena slot of its own.
    std::uint32_t slot_of (std::span<const std::uint8_t> pixels);
    /// Step 4 of make_tile, the samples' too: @p tile encoded from its RGB24 @p slot (or its RGBA @p pixels on the CPU
    /// without one), on the device or the CPU, the same way for both; its result to encoded().
    void encode_tile (const TilePlace& tile, std::uint32_t slot, std::span<const std::uint8_t> pixels, std::uint32_t sample);
    // RTM Encode_35: a written tile's RGB24 slot handed to the device's AV1 encoder; its completion goes on here.
    void submit_device_tile (const TilePlace& tile, std::uint32_t slot, std::uint32_t sample);
    /// RTM Encode_35: a device's encode of @p tile delivered, on the pool: its stream, scores and pixels, or the device's
    /// failure (@p outcome), to encoded().
    void on_device_encoded (const TilePlace& tile, std::uint32_t slot, std::uint32_t sample, TileScore score, const Result& outcome,
                            TileEncoded& delivered);
#if IRIS_SLIDE_VIDEO_EXT
    /// RTM Encode_40: @p tile encoded by Vulkan video, from its arena @p slot where it has one, else from its RGBA
    /// @p pixels; its completion goes on in encoded(), as the device's does.
    void submit_video_tile (const TilePlace& tile, std::uint32_t slot, std::span<const std::uint8_t> pixels, std::uint32_t sample);
    /// RTM Encode_45: a vulkan tier's encode of @p tile delivered, on the pool: its reconstruction @p picture, where the tile
    /// is scored, turned into its decoded RGB, then the tile's work goes on in encoded().
    void on_video_encoded (const TilePlace& tile, std::uint32_t slot, std::uint32_t sample, Encoded&& delivered, const Iris::Buffer& picture);
    /// RTM Encode_40, Encode_41: the Vulkan video tier started, its tile arena @p arena_bytes; where Vulkan video does not
    /// start, passed over for the CPU with the reason kept for the log, or, asked for outright, refused naming it.
    void start_vulkan_tier (std::size_t arena_bytes);
#endif
    /// An encode's result to its sample (finish_sample) or its tile (finish_tile), on a worker.
    void encoded (const TilePlace& tile, std::uint32_t slot, std::uint32_t sample, Encoded&& result) noexcept;
    /// RTM Encode_13: a written tile's stream copied into the Builder's claimed space the moment it exists
    /// (append_tile claims by compare-and-swap and is safe from any thread), and the stream room its row reserved let go.
    void append_stream (const TilePlace& tile, const Buffer& stream);
    /// Steps 4 to 6 of make_tile once @p tile is encoded: its stream written, a base tile scored, its pixels let go and the
    /// tiles above ticked, each it completes made on this worker.
    void finish_tile (const TilePlace& tile, std::uint32_t slot, Encoded&& result) noexcept;
#if IRIS_CORE_DEVICE_ACTIVE
    /// RTM Encode_34: takes the parent build's device tiles for this encode; throws the reason where it cannot.
    void start_parent_tier ();
#endif
    /// Step 2a of make_tile: base tile @p tile's RGBA into @p pixels, read from the source or made from its RGB24 slot.
    void fill_base_tile (const TilePlace& tile, std::vector<std::uint8_t>& pixels);
    /// Step 2b and 3 of make_tile: @p tile, above the base, reduced 2x from its window below into @p pixels, plane by plane.
    void reduce_tile (const TilePlace& tile, std::vector<std::uint8_t>& pixels);
    /// Makes @p tile: reads a base tile or reduces one above the base from its window, encodes it where its layer is
    /// written, lets go of what it no longer needs, and adds to @p ready each tile above it now complete. False when
    /// the encode stopped or the tile failed, which fails the encode.
    bool make_tile (const TilePlace& tile, std::vector<TilePlace>& ready) noexcept;
    /// Steps 4 to 6 of make_tile once @p tile's pixels are made, here or on the device: encoded where its layer is
    /// written, else let go of and the tiles above ticked, each it completes added to @p ready.
    void made_tile (const TilePlace& tile, std::vector<TilePlace>& ready);
    /// One holder of @p tile's pixels lets go; the last frees them and uncharges them.
    void let_go_of_pixels (const TilePlace& tile) noexcept;
    /// Calls @p each with every tile of the layer below that @p tile's reduction reads, its window: rows and columns
    /// 2i - 1 to 2i + 2 of its own row and column i (window_below), clamped to the layer. @p tile is above the base.
    template <class Each>
        requires std::invocable<Each&, TilePlace>
    void for_each_source (const TilePlace& tile, Each&& each) const
    {
        const Layer& below = _layers[tile.depth - 1];
        const auto [first_row, last_row] = window_below(tile.row, below.tiles_down);
        const auto [first_column, last_column] = window_below(tile.column, below.tiles_across);
        for (std::uint32_t row = first_row; row <= last_row; ++row)
            for (std::uint32_t column = first_column; column <= last_column; ++column) each(TilePlace {tile.depth - 1, row, column});
    }
    /// Calls @p each with every tile of the layer above whose reduction reads @p tile: those whose window
    /// (for_each_source) holds it. A reader's index is within one of half the tile's, so along each axis the three
    /// candidates are checked against window_below itself. @p tile is below the last layer.
    template <class Each>
        requires std::invocable<Each&, TilePlace>
    void for_each_reader (const TilePlace& tile, Each&& each) const
    {
        const Layer& here = _layers[tile.depth];
        const Layer& above = _layers[tile.depth + 1];
        const auto readers_of = [](std::uint32_t index, std::uint32_t count_here, std::uint32_t count_above, auto&& on_reader) {
            const std::uint32_t first = index / 2 >= 1 ? index / 2 - 1 : 0, last = std::min(index / 2 + 1, count_above - 1);
            for (std::uint32_t reader = first; reader <= last; ++reader) {
                const auto [reads_from, reads_to] = window_below(reader, count_here);
                if (index >= reads_from && index <= reads_to) on_reader(reader);
            }
        };
        readers_of(tile.row, here.tiles_down, above.tiles_down, [&readers_of, &each, &tile, &here, &above](std::uint32_t reader_row) {
            readers_of(tile.column, here.tiles_across, above.tiles_across, [&each, &tile, reader_row](std::uint32_t reader_column) {
                each(TilePlace {tile.depth + 1, reader_row, reader_column});
            });
        });
    }
    /// Counts one tile of row @p row of layer @p depth made; the row's last marks it DONE and calls advance().
    void count_tile_made (std::uint32_t depth, std::uint32_t row) noexcept;
    /// Appends a done row's streams to the Builder, in schedule order, and lets go of them.
    void write (const ScheduledRow& scheduled);
    /// Seals the slide: the structure after the tiles, the cipher, the metadata and the file summary, then the
    /// rename into place and the log.
    void finish ();
    /// The caller's I2S pairs as the slide's attributes block, sorted by key; NULL_OFFSET when there are none.
    Iris::File::Offset append_attributes ();
    /// The layers as IFE numbers them: from the lowest resolution, whose scale is 1.
    Iris::Extent ife_extent () const;
    /// The plane count IFE records for a layer and a stream: 0, which IFE reads as one plane, for
    /// a single plane, and the Z-stack's count otherwise.
    std::uint16_t z_planes () const noexcept { return _planes > 1 ? static_cast<std::uint16_t>(_planes) : 0; }
    /// The in-focus plane, the one Iris-Slide shows (shown_plane, the middle): a Z-stack's model samples
    /// are chosen, decoded and trained on it, and its tiles are scored on it (decided 2026-12-03); 0 for one plane.
    std::uint16_t focus_plane () const noexcept { return shown_plane(static_cast<std::uint16_t>(_planes)); }
    /// The in-focus plane of a tile's @p pixels, every plane's RGBA in plane order.
    std::span<const std::uint8_t> focus_pixels (std::span<const std::uint8_t> pixels) const noexcept
    {
        return pixels.subspan(std::size_t{focus_plane()} * TILE_BYTES, TILE_BYTES);
    }
    /// The in-focus plane of @p stream decoded as a viewer decodes it, as RGB8. Throws naming @p tile
    /// and the buffer the decoder wrote, when it wrote into another than the one given.
    std::vector<std::uint8_t> decoded_focus (const Buffer& stream, const std::string& tile) const;
    /// Records the encode's first failure, @p why, and stops it: an ACTIVE or SEALING encode becomes FAILED.
    void fail (const std::string& why) noexcept;
    /// Adds @p bytes, negative to release them, to what the encode holds (D26), and raises the peak with it.
    void charge (std::int64_t bytes) noexcept;
    /// What a row of layer @p depth charges when it starts: its tiles' pixels and, for a written
    /// layer, room for each tile's compressed stream, settled to the stream's size once it is made,
    /// so a stream waiting its turn to be written is inside the budget (ZStackBudget_27.10). A
    /// compressed tile is taken to be no larger than its pixels, which the Builder's capacity assumes too.
    std::uint64_t row_charge (std::uint32_t depth) const noexcept
    {
        const std::uint64_t stream_room = _layers[depth].is_written ? _tile_bytes : 0;
        return std::uint64_t{_layers[depth].tiles_across} * (_tile_bytes + stream_room);
    }
    /// RTM Encode_34: the working set the device's tiles bound, counted as charge() counts a tile's pixels:
    /// DEVICE_SLOTS_ADMITTED_TENTHS / TENTHS of its slots, so the tiles a base row admitted now claims later still find
    /// room; no bound without them.
    std::uint64_t device_tiles_bytes () const noexcept
    {
        return _device_tiles ? std::uint64_t{_device_tiles->slots_max} * _tile_bytes * DEVICE_SLOTS_ADMITTED_TENTHS / TENTHS
                             : std::numeric_limits<std::uint64_t>::max();
    }
    /// Queues @p body on the pool as one of this encoder's tasks; a pool that refuses it fails the encode.
    void issue (std::invocable auto&& body);

    // MARK: The cipher (RTM Encode_21, Encode_22, Encode_23): its stages, before the main encode (D34)
    void score_candidates ();
    void choose_samples () noexcept;
    void prepare_sample (std::uint32_t sample) noexcept;
    /// A sample's encode kept, decoded where the device did not decode it; the last one trains the model.
    void finish_sample (std::uint32_t sample, std::uint32_t slot, Encoded&& result) noexcept;
    void train_model () noexcept;
    /// The trainer's completion, under the completion guard's lock: takes @p model when the encode is active.
    void on_model_trained (const Result& result, TrainedModel&& model) noexcept;
    void fit_codebook () noexcept;
    /// RTM Encode_39: the fitted codebook handed to the device's pick, where the model offers one; under fit_codebook's catch.
    void start_device_pick ();
    /// Scores a finest-layer tile as decoded (dav1d where @p result holds no decode, Fidelity::score where it holds no
    /// squared error), and hands it on to the model's inference in its batch.
    /// True where the tile went on to its batch's pick on the device, which holds its slot until the pick lets it go.
    bool score_finest_tile (std::uint32_t column, std::uint32_t row, std::span<const std::uint8_t> pixels, Encoded& result);
    /// Each tile of @p images against the tile of @p sources at the same place, its SSIM added to the score
    /// @p scores names for it, when the encode asks for SSIM (ScoreOnce_45.5); nothing otherwise.
    void add_ssim (std::span<const std::uint8_t> images, std::span<const std::uint8_t> sources,
                   std::span<Fidelity::Score* const> scores) const;
    // RTM Encode_29 (InferenceHookBatched_45.3): the model's inference handed batches of tiles, the
    // training samples' and then the finest layer's, each run on from its completion: nothing waits.
    struct InferenceRun;
    void infer_samples () noexcept;
    void issue_run (const std::shared_ptr<InferenceRun>& run) noexcept;
    [[nodiscard]] ModelInference on_run_completed (const std::shared_ptr<InferenceRun>& run, Result result) noexcept;
    void use_run_corrections (const std::shared_ptr<InferenceRun>& run, const Result& result) noexcept;
    void finish_finest_tile (const std::shared_ptr<InferenceRun>& run, std::uint32_t tile) noexcept;
    /// Scores finest tile @p tile of @p run with the model and, given a codebook, picks and codes its indices; throws
    /// naming what failed.
    void score_with_model (const InferenceRun& run, std::uint32_t tile);
    [[nodiscard]] ModelInference let_go_of_run_claim (InferenceRun& run) noexcept;
    // RTM Encode_22, Encode_29: a run's claim on the caller's inference (_model.correct) from its call until
    // its completion, so the encoder lets the inference go once the encode has stopped and no run holds it.
    bool claim_inference () noexcept;
    // A claim returned, and the inference taken once no claim is held and the encode is done inferring:
    // each hands back what it lets go of, which the caller drops where it may (outside the guard's lock).
    [[nodiscard]] ModelInference return_inference_claim () noexcept;
    [[nodiscard]] ModelInference take_inference () noexcept;
    // RTM Encode_22: the caller's trainer (_cipher.trainer) taken once, by the training task to call
    // it or by a stopped encode to let it go, so a trainer that is never called is not held either.
    [[nodiscard]] bool take_trainer () noexcept;
    void release_trainer () noexcept;
    Iris::File::Offset lay_down_cipher ();
    // RTM Encode_25: the encode's log beside the slide (EncoderQualityLog_32.15).
    void write_log () const;
    std::string trainer_name () const;
    std::string inference_name () const;
    std::uint32_t finest_ife_layer () const noexcept;

    // MARK: State. The order is the order of construction; the pool, last, is destroyed first.
    EncoderDesc                  _desc;
    EncoderCipher                _cipher;        // the slide's model and codebook (RTM Encode_22)
    std::filesystem::path        _slide_file;    // <source stem>.<encoding>.iris in the destination
    std::filesystem::path        _partial_file;  // the hidden file the slide is written to, renamed to _slide_file when sealed
    std::unique_ptr<Source>      _source;
    Context                      _context;
    std::uint32_t                _planes;        // every tile's focal planes (RTM Encode_13)
    std::uint64_t                _tile_bytes;    // a tile's pixels: _planes × TILE_BYTES
    std::vector<Layer>           _layers;
    std::vector<ScheduledRow>    _schedule;
    // advance()'s cursors, under its claim: base rows started in row order, every row written in schedule order.
    std::uint32_t                _next_base_row = 0;
    std::optional<Source::FrameGrid> _frames;               // RTM Encode_13: set when the source is a grid of frames
    std::uint32_t                _next_frame_row = 0;       // step() alone: the first frame row not yet issued
    std::uint32_t                _base_rows_prepared = 0;   // step() alone: base rows whose tiles are white and counted
#if IRIS_SLIDE_VIDEO_EXT
    // RTM Encode_40 (ARCHITECTURE D49): the open build's Vulkan video tier, whose host memory the arena then is; declared
    // before the arena, so the arena is gone before the memory it names.
    std::unique_ptr<VideoExt::Av1Tiles> _video;
#endif
    std::unique_ptr<std::uint8_t[]> _arena_memory;          // RTM Encode_35: host memory, on the tiers below a parent's device
    std::unique_ptr<TileArena>   _arena;
    /// RTM Encode_34: a parent build's tier: every tile held through the device hooks.
    std::optional<DeviceTiles>   _device_tiles;
    EncodeTier                   _tier = EncodeTier::CPU;     // RTM Encode_35: the tier taken, for the log
    std::string                  _tier_fallback;              // why a faster tier was passed over, for the log
#if IRIS_SLIDE_VIDEO_EXT
    // RTM Decode_17: the source frames the vulkan tier's device decoded, and why a batch of them fell to the CPU, the
    // first such reason, kept once, for the log.
    std::atomic<std::uint64_t>   _frames_on_device {0};
    std::atomic<std::uint64_t>   _tiles_read_on_device {0};   // RTM Encode_42: base tiles the NV12 pass read from the arena's device copy
    std::atomic_flag             _frame_fallback_kept = ATOMIC_FLAG_INIT;
    std::string                  _frame_decode_fallback;
#endif
    // What ran the reference model, and why the device did not where it fell back: the log's, set by its trainer.
    std::shared_ptr<ModelRan>    _model_ran = std::make_shared<ModelRan>();
    // RTM Encode_39: the device's codebook pick, where the reference trainer's device model offers one; the encoder's alone.
    CodeWith                     _device_pick = nullptr;
    // EncoderDesc::write_order (CompletionOrder_47.24): tiles written in schedule order (D24), the default, so a slide is the
    // same bytes every run and a row of tiles one range of the file; or each as it completes, for an encode the write
    // limits. On a 30,609-tile slide neither was faster (2026-12-13: 22.2 and 23.1 s against 23.1 and 22.6 s).
    bool                         _ordered_write = true;
    std::uint32_t                _qindex = 0;
    std::size_t                  _next_row_to_write = 0;   // an index into _schedule
    std::uint32_t                _base_rows_in_flight = 0;   // base rows started and not yet written
    std::uint64_t                _tiles_total = 0;   // the tiles of every written layer, the denominator of progress
    std::atomic<std::uint64_t>   _tiles_written {0};
    std::uint64_t                _budget;
    std::uint64_t                _least_needed = 0;   // the least this slide can keep to; the floor under pressure
    std::uint64_t                _working_set = 0;   // what base rows are admitted against: the least, and rows to keep every worker busy
    PressureProbe                _pressure_probe;
    // advance()'s, under its claim: the last pressure read and when.
    MemoryPressure               _pressure = MemoryPressure::NORMAL;
    std::chrono::steady_clock::time_point _pressure_read_at {};
    std::uint64_t                _reserved = 0;   // kept free beside a base row: a row of every layer above it and every worker's scratch
    std::atomic<std::int64_t>    _resident_bytes {0};   // everything charged and not yet released
    std::atomic<std::int64_t>    _peak_resident_bytes {0};
    std::atomic<bool>            _advance_claimed {false};   // advance()'s claim
    std::atomic<std::uint32_t>   _advance_requests {0};   // calls to advance() since its claimant last looked
    std::atomic<Phase>           _phase {Phase::READY};
    std::atomic_flag             _failure_claimed = ATOMIC_FLAG_INIT;
    std::array<char, ERROR_CAPACITY> _failure_message {};
    Iris::File::Builder          _builder;
    // The cipher (EncoderTakesNetwork_32.5): the candidates scored, the samples kept, the model as its
    // trainer handed it back, the codebook fitted to it and each finest-layer tile's coded indices.
    struct Candidate { std::uint32_t column = 0, row = 0; double score = 0.0; };   // a finest-layer tile and its tissue_score
    std::vector<Candidate>                 _candidates;
    std::atomic<std::uint32_t>             _cipher_tasks_left {0};   // the candidates to score, then the samples to prepare; the last of each goes on
    std::vector<std::uint32_t>             _chosen_candidates;   // indices into _candidates, best first
    std::vector<Encoded>                   _sample_encoded;   // one a chosen tile, encoded as every tile is
    std::vector<std::vector<std::uint8_t>> _sample_source;   // RGB8, one a chosen tile
    std::vector<ModelSample>               _train_samples;
    TrainedModel                           _model;
    // RTM Encode_29: a batch handed to the model's inference (_model.correct): its tiles, whose spans the
    // inference reads and writes until it completes; the claim on the inference it holds, returned once
    // both the call has returned and its completion has been called (`claim_shares`), so a completion called
    // inside the call never lets go of the inference that is running; the bytes it holds against the budget.
    struct InferenceRun {
        bool                       is_samples = false;   // the training samples, or the finest layer's tiles
        std::size_t                first_index = 0;      // the first sample's or finest tile's index
        std::uint32_t              tiles = 0;
        std::vector<std::uint8_t>  decoded;           // tiles x RGB8, one after another
        std::vector<float>         corrections;       // one a value of `decoded`
        std::int64_t               charged_bytes = 0;
        std::atomic_flag           completed = ATOMIC_FLAG_INIT;   // the completion called, or the call threw first
        std::atomic<std::uint32_t> claim_shares {2};  // the call's and the completion's
        std::atomic<std::uint32_t> tiles_unscored {0};   // the run's finest tiles not yet scored
        // RTM Encode_39: a run coded on the device: its sources in, each cell's entry and each tile's
        // squared errors out, in place of the corrections.
        bool                       is_coded = false;
        std::vector<TileSlot>      slots;   // RTM Encode_34: its tiles' slots, in place of `decoded` and `source`
        std::vector<std::uint8_t>  source;
        std::vector<std::uint16_t> indices;
        std::vector<std::uint64_t> model_squared, drawn_squared, tissue_weight;
        std::vector<double>        model_tissue_squared, drawn_tissue_squared;
    };
    ModelCode                    _device_code;   // RTM Encode_39: the device's pick, once the codebook is fitted
    bool                         _has_inference = false;    // the model came with its inference: set before any tile is read
    std::uint32_t                _batch_tiles = 1;   // _model.batch_tiles, checked
    // Each finest tile's decoded and source RGB8 from its score until its run is made and it is scored, each
    // written by the tile's own worker alone; and each batch of _batch_tiles tiles' count of tiles to come,
    // the tile that ends it making the batch's run (claim and move on, so the batches are the same for any
    // worker count).
    std::vector<std::vector<std::uint8_t>> _finest_decoded, _finest_source;
    std::unique_ptr<std::atomic<std::uint32_t>[]> _batch_tiles_left;
    std::atomic<std::uint64_t>   _finest_tiles_scoring {0};       // finest tiles handed on to the inference and not yet scored
    std::vector<std::vector<float>> _sample_corrections;   // the codebook's fit samples', charged while held
    std::int64_t                 _sample_corrections_charge = 0;
    std::atomic<std::uint32_t>   _sample_runs_left {0};   // the samples' runs not yet finished
    // RTM Encode_22: the tasks holding a claim on _model.correct, and whether it was let go
    // (claim_inference, return_inference_claim, take_inference).
    std::atomic<std::uint32_t>   _inference_claims {0};
    std::atomic_flag             _inference_released = ATOMIC_FLAG_INIT;
    std::atomic_flag             _trainer_taken = ATOMIC_FLAG_INIT;   // take_trainer
    std::optional<CipherCodebook> _codebook;
    std::vector<CodedTile>       _coded_tiles;      // one a finest-layer tile, row-major
    Iris::File::CipherRunPlacement _cipher_run {};   // where append_cipher laid the cipher down; empty without one (RTM Encode_27)
    // The encode's scores for its log (EncoderQualityLog_32.15): each finest-layer tile's shown plane as
    // decoded, with the model and as drawn with the codebook, written by the tile's own worker and
    // summed in tile order once the slide is sealed, so the log is the same for any worker count; when the
    // encode and the training started, and how long the training took.
    struct TileScores { Fidelity::Score decoded, model, drawn, tissue_decoded, tissue_model, tissue_drawn; };   // tissue: TissueWeighted_47.7
    std::vector<TileScores>      _finest_scores;   // one a finest-layer tile, row-major
#if IRIS_SLIDE_ONNX_RUNTIME
    std::unique_ptr<const OnnxSsim> _ssim;   // the log's SSIM, made when the encode asks for it (ScoreOnce_45.5)
#endif
    std::chrono::steady_clock::time_point _encode_started {}, _training_started {};
    double                       _training_seconds = 0.0;
    /// What the completions handed to a caller reach, the trainer's and each inference run's: this encoder while it
    /// lives, under the mutex the destructor takes to clear it, and whether the trainer's completion has been called,
    /// so a late call or a second one does nothing.
    struct CompletionGuard {
        std::mutex       mutex;
        Encoder_t*       encoder = nullptr;
        std::atomic_flag called  = ATOMIC_FLAG_INIT;
    };
    std::shared_ptr<CompletionGuard> _completion_guard = std::make_shared<CompletionGuard>();
    /// Calls @p work with the encoder under @p guard's lock where the encoder is still alive: the start of a completion
    /// called from a device's or the video encoder's thread, after which the encoder may be gone.
    template <class Work>
        requires std::invocable<Work&, Encoder_t&>
    static void if_alive (CompletionGuard& guard, Work&& work)
    {
        const std::lock_guard lock(guard.mutex);
        if (guard.encoder != nullptr) work(*guard.encoder);
    }
    // Declared last, destroyed first: the pool's destructor runs its pending tasks, so nothing
    // above is destroyed while a task can still reach it.
    std::unique_ptr<Iris::Async::Pool> _pool;
};

Encoder_t::Encoder_t (const EncoderDesc& desc, const EncoderCipher& cipher, std::unique_ptr<Source> source, std::uint64_t budget, PressureProbe probe) :
_desc           (desc),
_cipher         (cipher),
_slide_file     (desc.destination / output_file_name(desc.source, desc.encoding)),
_partial_file   (desc.destination / ("." + output_file_name(desc.source, desc.encoding) + ".partial")),
_source         (std::move(source)),
_context        (create_context(ContextCreateInfo {})),
_planes         (_source->planes()),
_tile_bytes     (std::uint64_t{TILE_BYTES} * _planes),
_budget         (budget),
_pressure_probe (probe),
_pool           (std::make_unique<Iris::Async::Pool>(desc.concurrency))
{
    // 1. The cipher's options. RTM Encode_20: a precision left unset is the default, fp16.
    if (!_cipher.precision) _cipher.precision = PRECISION_DEFAULT;
#if IRIS_SLIDE_ONNX_RUNTIME
    // RTM Encode_25 (ScoreOnce_45.5): SSIM's graph loaded once, when the encode asks for SSIM; check_cipher refused
    // the option in a build without ONNX Runtime.
    if (_cipher.log_ssim) _ssim = std::make_unique<const OnnxSsim>(RECUT_TILE);
#endif
    // 2. The layers, down to the one of a single tile.
    lay_out_layers();
    // 3. The memory a base row needs beside it: a row of every layer above the base and every worker's scratch, so
    //    the tiles that free memory can always be made. A worker keeps its reduction's scratch once it has reduced a
    //    tile (reduce_2x's, held by its thread), so that is counted for every worker, beside a read's scratch.
    const std::uint64_t worker_scratch = std::uint64_t{_desc.concurrency} * (_source->read_scratch_bytes() + REDUCE_SCRATCH_BYTES);
    for (std::uint32_t depth = 1; depth < _layers.size(); ++depth) _reserved += row_charge(depth);
    _reserved += worker_scratch;
    // 4. RTM Encode_11: the smallest budget this slide can keep to, refused when the budget is below it: the pixels of
    //    ROWS_HELD rows of every layer, one row's stream room per layer, and every worker's scratch; and at least one
    //    base row with the reserve beside it, since a base row is read with no row in flight whatever the budget.
    std::uint64_t rows_held_bytes = worker_scratch;
    for (std::uint32_t depth = 0; depth < _layers.size(); ++depth)
        rows_held_bytes += (ROWS_HELD - 1) * std::uint64_t{_layers[depth].tiles_across} * _tile_bytes + row_charge(depth);
    _least_needed = std::max(rows_held_bytes, row_charge(0) + _reserved);
    if (_budget < _least_needed)
        throw std::runtime_error("a memory budget of " + std::to_string(_budget) + " bytes is below the " +
                                 std::to_string(_least_needed) + " bytes this slide needs at once");
    // RTM Encode_13 (FrameCache_47.6): a source stored as a grid of frames has each frame decoded once and written into
    // every base tile it overlaps.
    _frames = _source->frame_grid();
    _ordered_write = _desc.write_order == TileWriteOrder::ROW_ORDER;
    if (_frames) {
        const std::size_t slot_bytes = TileArena::slot_bytes_of(std::size_t{RECUT_TILE} * RECUT_TILE * RGB_BYTES * _planes);
        // The arena holds no more base tiles than the budget can hold at once, and a row beside them, ARENA_ROWS rows at
        // most; it is charged to the budget for the whole encode (D26), below, where it is made.
        const std::size_t slots = std::min<std::size_t>(std::size_t{_layers[0].tiles_across} * ARENA_ROWS,
                                                        _budget / _tile_bytes + _layers[0].tiles_across);
        std::span<std::uint8_t> memory;
        // RTM Encode_35 (ARCHITECTURE D24 and D42, amended 2026-12-14; D48, D49): the first tier the build carries that
        // starts, the parent build's device, then Vulkan video, then the CPU, unless EncoderDesc::tier asks for one
        // (check_tier refused one this encode cannot take). A tier that cannot start is passed over, the reason kept for
        // the log (tier_fallback); the vulkan tier asked for outright and not started refuses the encode, naming why.
        _qindex = av1_qindex(std::uint32_t(_desc.quality));
#if IRIS_CORE_DEVICE_ACTIVE
        // RTM Encode_34: a parent's tier holds the tiles through the device hooks, where a base row and what it keeps
        // beside it fit in the hooks' slots at once (the working set below is counted in tiles' pixels, as the slots are).
        const bool is_av1_tile = _desc.encoding == TILE_ENCODING_AV1 && _planes == 1;
        const bool is_parent_wanted = _desc.tier == EncodeTier::FIRST_THAT_STARTS || _desc.tier == EncodeTier::PARENT;
        if (is_av1_tile && is_parent_wanted) {
            try {
                start_parent_tier();
            } catch (const std::exception& error) {
                _device_tiles.reset();
                _tier_fallback = std::string("parent: ") + error.what();
            }
        }
#endif
        if (!_device_tiles) {   // the tiers below a parent's device: the tiles' RGB24 in host memory
            // RTM Encode_11 (D26): the arena is held for the whole encode, beside every base row, so the budget keeps to
            // it; checked before any memory is taken for it.
            const std::uint64_t arena_bytes = std::uint64_t{slots} * slot_bytes;
            _reserved += arena_bytes;
            _least_needed += arena_bytes;
            if (_budget < _least_needed)
                throw std::runtime_error("a memory budget of " + std::to_string(_budget) + " bytes is below the " +
                                         std::to_string(_least_needed) + " bytes this slide needs at once, its tile arena's " +
                                         std::to_string(arena_bytes) + " among them");
#if IRIS_SLIDE_VIDEO_EXT
            // RTM Encode_42 (ZeroCopyTiles_48.13): on the vulkan tier the arena is the device's host memory, which the GPU
            // reads each base tile from where the frames' decode wrote it.
            const bool is_vulkan_wanted = _desc.tier == EncodeTier::FIRST_THAT_STARTS || _desc.tier == EncodeTier::VULKAN;
            if (_desc.encoding == TILE_ENCODING_AV1 && _planes == 1 && is_vulkan_wanted) start_vulkan_tier(slots * slot_bytes);
            if (_video) memory = _video->arena();
#endif
            if (memory.empty()) {
                _arena_memory = std::make_unique<std::uint8_t[]>(slots * slot_bytes);
                memory = std::span<std::uint8_t>(_arena_memory.get(), slots * slot_bytes);
            }
            _arena = std::make_unique<TileArena>(memory, slot_bytes);
        }
    }
    // 5. The order rows are written in, and a score for each finest-layer tile.
    make_schedule();
    _finest_scores.resize(std::size_t{_layers.front().tiles_across} * _layers.front().tiles_down);
    // 6. Each tile above the base counts the tiles it waits for, and each of those its readers.
    count_windows();
    // 7. RTM Encode_11 (FreedOnReduce_45.29): base rows are admitted against the slide's working set, the least it
    //    needs, plus as many rows as keep every worker busy where a row has fewer tiles than workers; the budget is the
    //    ceiling above that (D26 amended 2026-12-12). Admitted against the budget alone, rows were read far ahead of
    //    the layers above them, each holding its pixels.
    const std::uint32_t rows_for_workers = (_desc.concurrency + _layers[0].tiles_across - 1) / _layers[0].tiles_across;
    _working_set = _least_needed + std::uint64_t{rows_for_workers - 1} * row_charge(0);
}

#if IRIS_SLIDE_VIDEO_EXT
void Encoder_t::start_vulkan_tier (std::size_t arena_bytes)
{
    try {
        _video = std::make_unique<VideoExt::Av1Tiles>(arena_bytes);
        _tier = EncodeTier::VULKAN;
    } catch (const VideoExt::VideoUnavailable& refusal) {   // RTM Encode_41 (OpenGpuFallback_48.11)
        if (_desc.tier == EncodeTier::VULKAN) throw std::runtime_error(std::string("the vulkan tier did not start: ") + refusal.what());
        _tier_fallback += std::string(_tier_fallback.empty() ? "" : "; ") + "vulkan: " + refusal.what();
    }
}
#endif

#if IRIS_CORE_DEVICE_ACTIVE
void Encoder_t::start_parent_tier ()
{
    DeviceTiles tiles;
    const Result made = device_hooks::device_tiles(RECUT_TILE, tiles);
    if (made.failed()) throw std::runtime_error(made.message);
    _device_tiles = std::move(tiles);
    const std::uint32_t multiple = std::max(1U, _device_tiles->frame_columns_multiple);
    if (_frames->frame_columns % multiple != 0)
        throw std::runtime_error("the source's frames are " + std::to_string(_frames->frame_columns) +
                                 " columns wide; the device takes frames a multiple of " + std::to_string(multiple) + " wide");
    if (row_charge(0) + _reserved > device_tiles_bytes())
        throw std::runtime_error("a base row and what it keeps beside it need " + std::to_string((row_charge(0) + _reserved) / _tile_bytes) +
                                 " tiles; the device holds " + std::to_string(_device_tiles->slots_max));
    _tier = EncodeTier::PARENT;
}
#endif

void Encoder_t::lay_out_layers ()
{
    const std::uint32_t per_step = reductions_per_step(_desc.layer_step);
    for (LayerSize size = _source->size();; size = reduced(size)) {
        const auto depth = static_cast<std::uint32_t>(_layers.size());
        Layer& layer = _layers.emplace_back();
        layer.size         = size;
        layer.is_written   = depth % per_step == 0;
        layer.tiles_across = tiles_across(size);
        layer.tiles_down   = tiles_down(size);
        layer.rows         = std::vector<Row>(layer.tiles_down);
        for (auto& row : layer.rows) {
            row.pixels.resize(layer.tiles_across);
            row.streams.resize(layer.tiles_across);
            row.holders = std::vector<std::atomic<std::uint32_t>>(layer.tiles_across);
            for (auto& holders : row.holders) holders.store(1);   // the tile itself, until it is encoded
            row.device_slots.assign(layer.tiles_across, NO_TILE_SLOT);
            row.tiles_to_make.store(layer.tiles_across);
            if (depth > 0) row.sources_left = std::vector<std::atomic<std::uint32_t>>(layer.tiles_across);
        }
        if (layer.is_written) _tiles_total += std::uint64_t{layer.tiles_across} * layer.tiles_down;
        if (is_last_layer(size, depth, per_step)) break;
    }
}

void Encoder_t::make_schedule ()
{
    // The order a sequential encode would make the rows in: after each base row, every row above it whose window's
    // last row below is now made, layer by layer upward. rows_made[depth] counts the rows of that layer scheduled.
    std::vector<std::uint32_t> rows_made(_layers.size(), 0);
    for (std::uint32_t base_row = 0; base_row < _layers[0].tiles_down; ++base_row) {
        _schedule.push_back({0, base_row});
        rows_made[0] = base_row + 1;
        for (std::uint32_t depth = 1; depth < _layers.size(); ++depth)
            while (rows_made[depth] < _layers[depth].tiles_down &&
                   window_below(rows_made[depth], _layers[depth - 1].tiles_down).second < rows_made[depth - 1])
                _schedule.push_back({depth, rows_made[depth]++});
    }
}

void Encoder_t::count_windows ()
{
    // RTM Encode_11 (FreedOnReduce_45.29): each tile above the base waits for every tile of its window below, and each
    // of those is held for it, so a tile's pixels go once the last tile above that reads them is made.
    for (std::uint32_t depth = 1; depth < _layers.size(); ++depth)
        for (std::uint32_t row = 0; row < _layers[depth].tiles_down; ++row)
            for (std::uint32_t column = 0; column < _layers[depth].tiles_across; ++column)
                for_each_source({depth, row, column}, [this, depth, row, column](const TilePlace& source) {
                    _layers[depth].rows[row].sources_left[column].fetch_add(1);
                    _layers[source.depth].rows[source.row].holders[source.column].fetch_add(1);
                });
}

Encoder_t::~Encoder_t ()
{
    // 1. A completion that comes later, the trainer's or an inference run's, finds no encoder.
    {
        const std::lock_guard lock(_completion_guard->mutex);
        _completion_guard->encoder = nullptr;
    }
    // 2. An active encode is interrupted first, so dropping the encoder stops it instead of waiting
    //    for it to end; a SEALING one completes, since the pool runs its last task.
    auto active = Phase::ACTIVE;
    const bool is_interrupted = _phase.compare_exchange_strong(active, Phase::INTERRUPTED);
    // 3. Every task ends while _pool still names the pool: a task may issue another (infer_samples' runs,
    //    a run's tiles), and unique_ptr::reset clears the pointer before the pool's own destructor runs the
    //    tasks still pending, so a task issuing then would reach no pool. terminate() joins the workers;
    //    wait_until_complete() runs every pending task, each of which finds the encode stopped and issues
    //    nothing more.
    if (is_interrupted) _pool->terminate();
    else _pool->wait_until_complete();
    _pool.reset();
    // 4. The partial file's mapping is released, and the file removed unless it was sealed and renamed into place.
    _builder = Iris::File::Builder();
    if (_phase.load() != Phase::DONE) {
        std::error_code ignored;                     // nothing to report: the file may never have been made
        std::filesystem::remove(_partial_file, ignored);
    }
}

void Encoder_t::issue (std::invocable auto&& body)
{
    // Each task runs marked as this encoder's (t_encoder_of_task), so a last handle dropped inside it ends the
    // encoder off the pool (make_encoder's deleter).
    const bool is_issued = _pool->issue_task([this, task = std::forward<decltype(body)>(body)]() mutable noexcept {
        const EncoderTaskScope marked(this);
        task();
    });
    if (!is_issued) fail("the encoder's thread pool refused a task: it was terminated");
}

// RTM Encode_22: a claim is counted before the phase is read, and a stop is written before the count
// is read (fail, interrupt), both sequentially consistent, so either a claimant sees the encode stopped
// and calls nothing, or the stop sees the claimant, whose return then lets the inference go.
bool Encoder_t::claim_inference () noexcept
{
    _inference_claims.fetch_add(1);
    if (_phase.load() == Phase::ACTIVE) return true;
    const ModelInference let_go = return_inference_claim();   // ends here, and with it whatever the inference held
    return false;
}

namespace {
/// Whether an encode in @p phase calls the inference no more: sealing or sealed, failed or interrupted.
bool is_done_inferring (Phase phase) noexcept
{
    switch (phase) {
        case Phase::READY:
        case Phase::ACTIVE: return false;
        case Phase::SEALING:
        case Phase::DONE:
        case Phase::FAILED:
        case Phase::INTERRUPTED: return true;
    }
    return true;   // unreachable: every Phase is listed
}
} // namespace

ModelInference Encoder_t::return_inference_claim () noexcept
{
    const bool is_last_claim = _inference_claims.fetch_sub(1) == 1;
    const Phase phase = _phase.load();
    if (!is_last_claim || !is_done_inferring(phase)) return nullptr;
    return take_inference();
}

// RTM Encode_22: the inference moved out once; whoever holds what this returns lets it go.
ModelInference Encoder_t::take_inference () noexcept
{
    const bool was_released = _inference_released.test_and_set();
    if (was_released) return nullptr;   // once
    ModelInference taken = std::move(_model.correct);
    _model.correct = nullptr;
    return taken;
}

bool Encoder_t::take_trainer () noexcept
{
    const bool was_taken = _trainer_taken.test_and_set();
    return !was_taken;
}

void Encoder_t::release_trainer () noexcept
{
    const bool is_ours = take_trainer();
    if (!is_ours) return;   // the training task took it, and let it go before calling it
    const ModelTrainer let_go = std::move(_cipher.trainer);
    _cipher.trainer = nullptr;
}   // let_go ends here, and with it whatever the caller's trainer held

void Encoder_t::dispatch ()
{
    // 1. The encoder is claimed for this one encode: a second dispatch, or one after an interrupt, is refused.
    auto ready = Phase::READY;
    const bool is_claimed = _phase.compare_exchange_strong(ready, Phase::ACTIVE);
    if (!is_claimed)
        throw std::runtime_error(std::string("the encoder was already dispatched (") + phase_name(ready) +
                                 "); an encoder encodes once");
    // The encode's start, set only by the dispatch that claimed it: a refused second dispatch would otherwise write it
    // while the first encode's workers read it for the log (NoStalls_45.31, found by ThreadSanitizer).
    _encode_started = std::chrono::steady_clock::now();
    // 2. The partial file is made, with the tile table's layers declared, before any tile is appended to it.
    try {
        std::filesystem::remove(_partial_file);
        _builder = Iris::File::Builder::create({
            // A compressed tile never outgrows its raw pixels; only written pages cost disk.
            .capacity    = Iris::File::BuilderCreateInfo{}.capacity + _tiles_total * _tile_bytes,
            .filepath    = _partial_file,
            // A single-plane layer's streams go unframed; a Z-stacked layer's are framed by the Builder
            // whatever this says, since the frame is where IFE records a tile's plane count (RTM Encode_13).
            .tile_frames = false,
        });
        // RTM Encode_13: a Z-stack's every layer carries every plane; one plane leaves the layers single-plane.
        const Iris::Extent extent = ife_extent();
        _builder.set_tile_table({.encoding = _desc.encoding, .format = Iris::FORMAT_R8G8B8A8, .extent = extent,
                                 .planes = std::vector<std::uint16_t>(extent.layers.size(), z_planes())});
    } catch (const std::exception& error) {
        fail(error.what());
        throw;
    }
    // 3. The first step runs on the pool, so the caller's thread never does the encode's work: the
    //    cipher's fit first when the slide has one (D34), else the main encode.
    _completion_guard->encoder = this;
    if (_cipher.model == EncoderModel::MODEL_NONE) {
        issue([this] { advance(); });
        return;
    }
    issue([this] {
        try {
            score_candidates();
        } catch (const std::exception& error) {
            fail(std::string("the slide's model samples were not read: ") + error.what());
        }
    });
}

std::uint32_t Encoder_t::finest_ife_layer () const noexcept
{
    return static_cast<std::uint32_t>(ife_extent().layers.size() - 1);
}

// RTM Encode_21: a grid of candidate tiles over the finest layer, each read and its in-focus plane
// scored for tissue detail on its own task; the last to finish chooses.
void Encoder_t::score_candidates ()
{
    // 1. The grid: at most CIPHER_CANDIDATES_ACROSS a side, each candidate at the center of its cell of the layer.
    const Layer& finest = _layers.front();
    const std::uint32_t grid_across = std::min(finest.tiles_across, CIPHER_CANDIDATES_ACROSS);
    const std::uint32_t grid_down   = std::min(finest.tiles_down, CIPHER_CANDIDATES_ACROSS);
    for (std::uint32_t grid_row = 0; grid_row < grid_down; ++grid_row)
        for (std::uint32_t grid_column = 0; grid_column < grid_across; ++grid_column)
            _candidates.push_back({.column = static_cast<std::uint32_t>((std::uint64_t{2 * grid_column + 1} * finest.tiles_across) / (2 * grid_across)),
                                   .row    = static_cast<std::uint32_t>((std::uint64_t{2 * grid_row + 1} * finest.tiles_down) / (2 * grid_down))});
    // 2. A task a candidate; the last one scored chooses the samples.
    _cipher_tasks_left.store(static_cast<std::uint32_t>(_candidates.size()));
    for (std::size_t candidate = 0; candidate < _candidates.size(); ++candidate)
        issue([this, candidate] {
            try {
                if (_phase.load() != Phase::ACTIVE) return;
                std::vector<std::uint8_t> pixels(_tile_bytes);
                _source->read_tile(_candidates[candidate].column, _candidates[candidate].row, pixels);
                _candidates[candidate].score = tissue_score(focus_pixels(pixels), RECUT_TILE);
            } catch (const std::exception& error) {
                fail(std::string("a candidate tile for the slide's model was not read: ") + error.what());
                return;
            }
            const bool is_last_candidate = _cipher_tasks_left.fetch_sub(1) == 1;
            if (is_last_candidate) choose_samples();
        });
}

// RTM Encode_21: the candidates with the most tissue, up to the samples asked for, best first; a task each to
// prepare them. A slide of glass alone has no tissue to train on, and goes straight to the main encode.
void Encoder_t::choose_samples () noexcept
{
    try {
        // 1. The candidates by score, best first; a stable sort, so equal scores keep the grid's order every run.
        std::vector<std::uint32_t> by_score(_candidates.size());
        for (std::uint32_t candidate = 0; candidate < by_score.size(); ++candidate) by_score[candidate] = candidate;
        std::stable_sort(by_score.begin(), by_score.end(),
                         [this](std::uint32_t left, std::uint32_t right) { return _candidates[left].score > _candidates[right].score; });
        for (const std::uint32_t candidate : by_score)
            if (_chosen_candidates.size() < _cipher.samples && _candidates[candidate].score > 0.0) _chosen_candidates.push_back(candidate);
        if (_chosen_candidates.empty()) {   // glass alone: no tissue to train on, so the slide is written without a cipher
            issue([this] { advance(); });
            return;
        }
        // 2. A task a chosen sample; the last one encoded trains the model.
        _sample_encoded.resize(_chosen_candidates.size());
        _sample_source.resize(_chosen_candidates.size());
        _cipher_tasks_left.store(static_cast<std::uint32_t>(_chosen_candidates.size()));
        for (std::uint32_t sample = 0; sample < _chosen_candidates.size(); ++sample) issue([this, sample] { prepare_sample(sample); });
    } catch (const std::exception& error) {
        fail(std::string("the slide's model samples were not chosen: ") + error.what());
    }
}

/// RTM Encode_34: frames handed to the device's tiles, held until the batch's completion: each frame's codestream
/// or pixels and its pieces, which the device reads until then, and the frames' columns in the row.
struct Encoder_t::FramesOnDevice {
    std::uint32_t                          frame_row = 0;
    std::vector<std::uint32_t>             columns;
    std::vector<std::vector<std::uint8_t>> owned;
    std::vector<std::vector<FramePiece>>   pieces;
    std::vector<FrameWrite>                frames;
};

// RTM Encode_22: a chosen tile read and encoded by encode_tile, as the main encode encodes every tile, the samples all
// submitted at once; its in-focus plane decoded as the main encode decodes it.
void Encoder_t::prepare_sample (std::uint32_t sample) noexcept
{
    try {
        if (_phase.load() != Phase::ACTIVE) return;
        const Candidate& tile = _candidates[_chosen_candidates[sample]];
        std::vector<std::uint8_t> pixels(_tile_bytes);
        _source->read_tile(tile.column, tile.row, pixels);
        _sample_source[sample] = rgb_of(focus_pixels(pixels));
        const TilePlace place {.depth = 0, .row = tile.row, .column = tile.column};
        if (!_device_tiles) {
            encode_tile(place, _arena ? slot_of(pixels) : NO_SLOT, pixels, sample);
            return;
        }
        // RTM Encode_34: the sample's source written into a slot of its own as a frame of one tile, named past the
        // base tiles' names, then encoded from there as every tile is.
        auto upload = std::make_shared<FramesOnDevice>();
        upload->pieces.push_back({FramePiece {.tile = SAMPLE_TILES + sample, .width = RECUT_TILE, .height = RECUT_TILE}});
        upload->owned.push_back(_sample_source[sample]);   // the device reads it until the write completes, the encoder perhaps gone
        upload->frames.push_back({.rgb = upload->owned.front(), .pieces = upload->pieces.front()});
        const Result handed = _device_tiles->write_frames(
            RECUT_TILE, RECUT_TILE, upload->frames, [guard = _completion_guard, upload, place, sample](Result result, FramesWritten written) {
                const std::lock_guard lock(guard->mutex);
                Encoder_t* encoder = guard->encoder;
                if (!encoder) return;
                if (result.failed() || written.slots.empty() || written.slots.front() == NO_TILE_SLOT) {
                    encoder->fail("a sample for the slide's model did not reach the device's tiles: " + result.message);
                    return;
                }
                const TileSlot slot = written.slots.front();
                encoder->issue([encoder, place, slot, sample] { encoder->encode_tile(place, slot, {}, sample); });
            });
        if (handed.failed()) fail("a sample for the slide's model was refused by the device's tiles: " + handed.message);
    } catch (const std::exception& error) {
        fail(std::string("a sample for the slide's model was not prepared: ") + error.what());
    }
}

void Encoder_t::finish_sample (std::uint32_t sample, std::uint32_t slot, Encoded&& result) noexcept
{
    if (_device_tiles) _device_tiles->release(slot);
    else if (slot != NO_SLOT) _arena->release(slot);
    try {
        if (_phase.load() != Phase::ACTIVE) return;
        const Candidate& tile = _candidates[_chosen_candidates[sample]];
        const std::string name = "the sample at tile (" + std::to_string(tile.column) + ", " + std::to_string(tile.row) + ")";
        if (!result.error.empty()) throw std::runtime_error(name + " did not encode: " + result.error);
        if (result.decoded.empty()) result.decoded = decoded_focus(result.stream, name);   // as a viewer decodes it
        _sample_encoded[sample] = std::move(result);
    } catch (const std::exception& error) {
        fail(std::string("a sample for the slide's model was not prepared: ") + error.what());
        return;
    }
    const bool is_last_sample = _cipher_tasks_left.fetch_sub(1) == 1;
    if (is_last_sample) train_model();
}

// RTM Encode_22: the samples handed to the trainer, every one trained on and none held out (the model is fitted to its
// own slide, decided 2026-12-13); the encoder goes on from the trainer's completion.
void Encoder_t::train_model () noexcept
{
    // 1. Every sample, best first.
    for (std::size_t sample_index = 0; sample_index < _chosen_candidates.size(); ++sample_index)
        _train_samples.push_back({.decoded = _sample_encoded[sample_index].decoded, .source = _sample_source[sample_index]});
    // 2. The completion the trainer calls once, from any thread, through the completion guard: a caller's trainer
    //    (MODEL_CALLER) hands back its model, the reference trainer its model and the device's pick (RTM Encode_39), which
    //    the encoder holds alone.
    const ModelTrainingInfo info {.tile_length = RECUT_TILE, .train = _train_samples, .concurrency = _desc.concurrency};
    const ReferenceTrained trained = [guard = _completion_guard](Result result, ReferenceModel model) {
        const bool was_called = guard->called.test_and_set();
        if (was_called) return;   // the completion is called once; a second call does nothing
        // RTM Encode_22: an encode still active takes `model`; otherwise it ends with this call's
        // parameters, after the lock below is released, since its inference may hold the encoder's
        // last handle, whose destruction takes the same lock.
        const std::lock_guard lock(guard->mutex);
        if (!guard->encoder) return;
        guard->encoder->_device_pick = std::move(model.code_with);
        guard->encoder->on_model_trained(result, std::move(model.model));
    };
    // 3. The trainer taken and called.
    try {
        // RTM Encode_22: an encode that stopped first has let the trainer go, and trains nothing.
        const bool is_ours = take_trainer();
        if (!is_ours) return;
        _training_started = std::chrono::steady_clock::now();
        if (_cipher.model != EncoderModel::MODEL_CALLER) {   // the reference model, on the parent's device or the CPU
            reference_trainer(*_cipher.precision, _model_ran)(info, trained);
            return;
        }
        const ModelTrainer trainer = std::move(_cipher.trainer);
        // RTM Encode_22: the shared encoder lets go of a caller's trainer before calling it, so a
        // trainer that holds its own Encoder ends no later than this call (style guide, Resources).
        _cipher.trainer = nullptr;
        const Result handed = trainer(info, [trained](Result result, TrainedModel model) { trained(result, {.model = std::move(model)}); });
        if (handed.failed()) fail("the slide's model trainer refused to train: " + handed.message);   // its completion will not come
    } catch (const std::exception& error) {
        fail(std::string("the slide's model trainer threw: ") + error.what());
    }
}

// RTM Encode_22: the trained model checked and kept, and the main encode's batches for its inference laid out.
void Encoder_t::on_model_trained (const Result& result, TrainedModel&& model) noexcept
{
    // 1. A stopped encode takes nothing; a failed training, no model, or a batch out of range fails the encode.
    if (_phase.load() != Phase::ACTIVE) return;
    if (result.failed()) { fail("the slide's model trainer failed: " + result.message); return; }
    if (model.onnx.empty()) { fail("the slide's model trainer handed back no model"); return; }
    if (model.batch_tiles == 0 || model.batch_tiles > INFERENCE_BATCH_MAX) {
        fail("the slide's model trainer handed back an inference of " + std::to_string(model.batch_tiles) + " tiles a batch; 1 to " +
             std::to_string(INFERENCE_BATCH_MAX) + " (INFERENCE_BATCH_MAX)");
        return;
    }
#if IRIS_SLIDE_ONNX_RUNTIME
    // 2. RTM Encode_24 (ModelChecked_45.22): every model the slide will carry, any trainer's, loaded by ONNX Runtime and held to
    // the contract's form (one input `tiles` and one output `corrections`, binary16, rank 4, 48 channels, the tile's cells
    // or named axes) before it is embedded, so no slide carries a model a reader cannot load.
    try {
        const OnnxModel checked(model.onnx, RECUT_TILE, OnnxDevice::CPU);
    } catch (const std::exception& refused) {
        fail(std::string("the slide's model trainer handed back a model ONNX Runtime refuses: ") + refused.what());
        return;
    }
#endif
    // 3. The model kept. A caller's model with no inference has nothing to infer, and goes on to the codebook's step.
    _training_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - _training_started).count();
    _model = std::move(model);
    _has_inference = static_cast<bool>(_model.correct);
    _batch_tiles = _model.batch_tiles;
    if (!_has_inference) { issue([this] { fit_codebook(); }); return; }
    // 4. The finest tiles' slots, and each batch's count of tiles to come: consecutive finest tiles, row-major,
    //    _batch_tiles a batch and the last one shorter, so the batches are the same for any worker count.
    const std::size_t finest_tiles = _finest_scores.size(), batches = (finest_tiles + _batch_tiles - 1) / _batch_tiles;
    try {
        _finest_decoded.resize(finest_tiles);
        _finest_source.resize(finest_tiles);
        _batch_tiles_left = std::make_unique<std::atomic<std::uint32_t>[]>(batches);
    } catch (const std::exception& error) {
        fail(std::string("the finest tiles' batches were not made: ") + error.what());
        return;
    }
    for (std::size_t batch = 0; batch < batches; ++batch)
        _batch_tiles_left[batch].store(static_cast<std::uint32_t>(std::min<std::size_t>(_batch_tiles, finest_tiles - batch * _batch_tiles)));
    // 5. The samples inferred first, for the codebook's fit.
    issue([this] { infer_samples(); });
}

// RTM Encode_29: the samples the codebook is fitted to, handed to the inference in batches of
// _batch_tiles; the last run to finish fits the codebook.
void Encoder_t::infer_samples () noexcept
{
    // The codebook is fitted to the first CODEBOOK_FIT_SAMPLES of the training samples, the most detailed (TissueWeighted_47.7).
    const std::size_t sample_count = std::min<std::size_t>(_train_samples.size(), CODEBOOK_FIT_SAMPLES);
    const std::size_t runs = (sample_count + _batch_tiles - 1) / _batch_tiles;
    if (runs == 0) { fit_codebook(); return; }
    const std::size_t tile_values = Model::tile_bytes(RECUT_TILE);
    // 1. The task issuing the runs holds a claim of its own while it issues, so a run that fails meanwhile
    //    cannot let the inference go, and with it the encoder's last handle, before the last run is issued.
    const bool is_claimed = claim_inference();
    if (!is_claimed) return;   // the encode stopped
    try {
        // 2. Room for every sample's corrections, charged before they arrive (D26).
        _sample_corrections.resize(sample_count);
        _sample_corrections_charge = std::int64_t(sample_count * tile_values * sizeof(float));
        charge(_sample_corrections_charge);
        // 3. A run a batch, its samples' decoded tiles copied back to back, each issued on a task of its own.
        _sample_runs_left.store(static_cast<std::uint32_t>(runs));
        for (std::size_t first_sample = 0; first_sample < sample_count; first_sample += _batch_tiles) {
            auto run = std::make_shared<InferenceRun>();
            run->is_samples = true;
            run->first_index = first_sample;
            run->tiles = static_cast<std::uint32_t>(std::min<std::size_t>(_batch_tiles, sample_count - first_sample));
            run->decoded.reserve(std::size_t{run->tiles} * tile_values);
            for (std::size_t sample_index = first_sample; sample_index < first_sample + run->tiles; ++sample_index) {
                const ModelSample& sample = _train_samples[sample_index];
                run->decoded.insert(run->decoded.end(), sample.decoded.begin(), sample.decoded.end());
            }
            issue([this, run] { issue_run(run); });
        }
    } catch (const std::exception& error) {
        fail(std::string("the samples were not handed to the slide's model: ") + error.what());
    }
    // 4. The issuing task's own claim returned.
    const ModelInference let_go = return_inference_claim();   // ends here, and with it whatever the inference held
}

// RTM Encode_29: a run handed to the inference under a claim, none once the encode has stopped. The
// completion takes the guard's lock only to issue a task (on_run_completed): the run goes on in the pool,
// where the encoder lives, and nothing that may hold the encoder's last handle is let go under the lock.
void Encoder_t::issue_run (const std::shared_ptr<InferenceRun>& run) noexcept
{
    // 1. Room for the run's corrections, the run charged for both its tiles and their corrections.
    try {
        if (!run->is_samples && _device_code) {   // RTM Encode_39: the sources go with it; no corrections come back
            run->is_coded = true;
            run->source.reserve(run->decoded.size());
            for (std::size_t tile = run->first_index; tile < run->first_index + run->tiles && run->slots.empty(); ++tile)   // DeviceTiles_47.8: in their slots
                run->source.insert(run->source.end(), _finest_source[tile].begin(), _finest_source[tile].end());
            run->indices.resize(std::size_t{run->tiles} * Model::cells_of(RECUT_TILE));
            run->model_squared.resize(run->tiles);
            run->drawn_squared.resize(run->tiles);
            run->model_tissue_squared.resize(run->tiles);
            run->drawn_tissue_squared.resize(run->tiles);
            run->tissue_weight.resize(run->tiles);
        } else {
            run->corrections.resize(run->decoded.size());
        }
        run->charged_bytes = std::int64_t(run->decoded.size() + run->source.size() + run->corrections.size() * sizeof(float));
        charge(run->charged_bytes);
    } catch (const std::exception& error) {
        fail(std::string("a batch for the slide's model was not made: ") + error.what());
        return;
    }
    // 2. A claim on the inference for the run, its two shares returned by the call and by the completion.
    const bool is_claimed = claim_inference();
    if (!is_claimed) { charge(-run->charged_bytes); return; }   // the encode stopped
    const InferenceBatch batch {.tile_length = RECUT_TILE, .tiles = run->tiles, .decoded = run->decoded, .corrections = run->corrections};
    CodeBatch code_batch {};
    if (run->is_coded)
        code_batch = {.tiles = run->tiles, .slots = run->slots, .decoded = run->decoded, .source = run->source, .indices = run->indices,
                      .model_squared = run->model_squared, .drawn_squared = run->drawn_squared,
                                     .model_tissue_squared = run->model_tissue_squared, .drawn_tissue_squared = run->drawn_tissue_squared,
                                     .tissue_weight = run->tissue_weight};
    // 3. The completion returns its share of the run's claim itself, under the guard's lock, so a task the
    //    pool discards or refuses after an interrupt loses no share; what that lets go of, the inference
    //    and anything it holds, the encoder's last handle among them, ends after the lock is released.
    InferenceDone on_inferred = [guard = _completion_guard, run](Result result) noexcept {
        const bool was_completed = run->completed.test_and_set();
        if (was_completed) return;   // the completion is called once; a second call does nothing
        ModelInference let_go;
        {
            const std::lock_guard lock(guard->mutex);
            if (guard->encoder) let_go = guard->encoder->on_run_completed(run, std::move(result));
        }
    };
    // 4. The call. One that refuses the batch calls no completion (ModelInference), so the completion's share goes here.
    const Result handed = run->is_coded ? _device_code(code_batch, std::move(on_inferred)) : _model.correct(batch, std::move(on_inferred));
    if (handed.failed()) {
        const bool was_completed = run->completed.test_and_set();
        fail("the slide's model inference refused its batch: " + handed.message);
        const ModelInference completion_let_go = was_completed ? ModelInference {} : let_go_of_run_claim(*run);
    }
    const ModelInference let_go = let_go_of_run_claim(*run);   // the call's share; what it lets go of ends here
}

// Under the guard's lock: the run goes on in the pool, and the completion's share of its claim is
// returned, what that lets go of handed back to be let go of after the lock.
ModelInference Encoder_t::on_run_completed (const std::shared_ptr<InferenceRun>& run, Result result) noexcept
{
    issue([this, run, result = std::move(result)] { use_run_corrections(run, result); });
    return let_go_of_run_claim(*run);
}

// One of a run's two shares of its claim returned; the second returns the claim itself.
ModelInference Encoder_t::let_go_of_run_claim (InferenceRun& run) noexcept
{
    const bool is_last_share = run.claim_shares.fetch_sub(1) == 1;
    if (!is_last_share) return nullptr;
    return return_inference_claim();
}

// RTM Encode_29: a completed run in the pool: the samples' corrections kept for the codebook, or each
// finest tile scored on a task of its own. It holds no share of the claim: the completion returned it.
void Encoder_t::use_run_corrections (const std::shared_ptr<InferenceRun>& run, const Result& result) noexcept
{
    const bool is_ok = result.succeeded() && _phase.load() == Phase::ACTIVE;
    if (result.failed()) fail("the slide's model inference failed: " + result.message);
    bool is_last_sample_run = false;
    if (is_ok && run->is_samples) {
        const std::size_t tile_values = Model::tile_bytes(RECUT_TILE);
        try {
            for (std::uint32_t tile = 0; tile < run->tiles; ++tile) {
                const auto tile_corrections = run->corrections.begin() + static_cast<std::ptrdiff_t>(tile * tile_values);
                _sample_corrections[run->first_index + tile].assign(tile_corrections, tile_corrections + static_cast<std::ptrdiff_t>(tile_values));
            }
        } catch (const std::exception& error) {
            fail(std::string("the samples' corrections were not kept: ") + error.what());
            return;
        }
        charge(-run->charged_bytes);
        is_last_sample_run = _sample_runs_left.fetch_sub(1) == 1;
    } else if (is_ok) {
        run->tiles_unscored.store(run->tiles);
        for (std::uint32_t tile = 0; tile < run->tiles; ++tile) issue([this, run, tile] { finish_finest_tile(run, tile); });
    }
    if (is_last_sample_run) fit_codebook();
}

// RTM Encode_23: the codebook fitted to the model's residual on the training samples, when the
// slide has one plane and the model came with its inference; then the main encode.
void Encoder_t::fit_codebook () noexcept
{
    try {
        if (_phase.load() != Phase::ACTIVE) return;   // the encode stopped
        // 1. RTM Encode_29: the model's inference of the samples the codebook is fitted to, made by infer_samples' runs;
        //    none for a caller's model with no inference.
        const std::span<const std::vector<float>> inferred(_sample_corrections);
        const std::span<const ModelSample> fit_samples =
            std::span<const ModelSample>(_train_samples).first(std::min<std::size_t>(_train_samples.size(), CODEBOOK_FIT_SAMPLES));
        const std::span<const std::vector<float>> trained = _has_inference ? inferred.first(fit_samples.size()) : inferred;
#if IRIS_SLIDE_ONNX_RUNTIME
        // 2. RTM Encode_24: the model run through ONNX Runtime before anything is fitted to it or embedded, held to the
        //    corrections the encode's inference made of the same samples.
        if (_cipher.validate) (void)validate_model(_model, fit_samples, trained, RECUT_TILE);
#endif
        // 3. The codebook, for a slide of one plane whose model infers here, and a slot for each finest tile's indices.
        if (_cipher.codebook_entries >= 2 && _planes == 1 && _has_inference) {
            _codebook = fit_cipher_codebook(fit_samples, trained, RECUT_TILE, _cipher.codebook_entries, _cipher.codebook_lambda,
                                            _desc.concurrency);
            _coded_tiles.resize(std::size_t{_layers.front().tiles_across} * _layers.front().tiles_down);
            start_device_pick();
        }
    } catch (const std::exception& error) {
        fail(std::string("the slide's model was not taken: ") + error.what());
        return;
    }
    // 4. The samples' encodes, sources and corrections are not needed again, so they go now; then the main encode.
    std::vector<Encoded>().swap(_sample_encoded);
    std::vector<std::vector<std::uint8_t>>().swap(_sample_source);
    _train_samples.clear();
    std::vector<std::vector<float>>().swap(_sample_corrections);
    charge(-_sample_corrections_charge);
    advance();
}

// RTM Encode_39: the codebook's pick on the device beside the model, where the model offers one; the CPU's code_tile
// otherwise, and where the log's SSIM needs the corrections themselves. A device that refuses is passed over, its
// reason kept for the log.
void Encoder_t::start_device_pick ()
{
    if (!_device_pick || _cipher.log_ssim) return;
    const std::vector<float> applied(_codebook->fitted.applied.begin(), _codebook->fitted.applied.end());
    const std::vector<float> bits(_codebook->fitted.bits.begin(), _codebook->fitted.bits.end());
    ModelCode code;
    const Result made = _device_pick(applied, bits, _cipher.codebook_lambda, code);
    if (made.failed()) {
        _model_ran->fallback += std::string(_model_ran->fallback.empty() ? "" : "; ") + "codebook pick on the CPU: " + made.message;
        return;
    }
    _device_code = std::move(code);
}

std::vector<std::uint8_t> Encoder_t::decoded_focus (const Buffer& stream, const std::string& tile) const
{
    Buffer decoded = Iris::Create_strong_buffer(TILE_BYTES);
    const Buffer written = _context->decompress_tile({.compressed = stream, .optionalDestination = decoded,
                                                      .desiredFormat = Iris::FORMAT_R8G8B8A8, .encoding = _desc.encoding,
                                                      .plane = focus_plane(), .length = RECUT_TILE});
    if (written != decoded)
        throw std::runtime_error(tile + " decoded into a buffer of " + std::to_string(written ? written->size() : 0) +
                                 " bytes in place of the one of " + std::to_string(TILE_BYTES) + " given");
    return rgb_of(std::span(static_cast<const std::uint8_t*>(decoded->data()), TILE_BYTES));
}

// RTM Encode_23, Encode_25: a finest-layer tile decoded as a viewer decodes it once it is compressed, and
// scored against its source as decoded; then kept until its batch is complete and handed to the model's
// inference, whose completion scores it with the model and the codebook (finish_finest_tile). A Z-stack's tile
// is scored on its in-focus plane, the one Iris-Slide shows (shown_plane), as a viewer opens it (decided
// 2026-12-03).
namespace {
/// TissueWeighted_47.7: the squared error of @p image against @p source, both RGB8 row-major, each value's weighted by its
/// pixel's tissue weight (Model::tissue_weight, its opacity, from the source), and the weights' sum as the values, so
/// Fidelity::psnr gives the tissue-weighted PSNR.
Fidelity::Score tissue_error (std::span<const std::uint8_t> image, std::span<const std::uint8_t> source) noexcept
{
    Fidelity::Score score;
    const std::size_t pixels = std::min(source.size(), image.size()) / RGB_BYTES;
    for (std::size_t pixel = 0; pixel < pixels; ++pixel) {
        const std::span<const std::uint8_t> from = source.subspan(pixel * RGB_BYTES, RGB_BYTES);   // red, green, blue
        const std::span<const std::uint8_t> made = image.subspan(pixel * RGB_BYTES, RGB_BYTES);
        const std::uint32_t weight = Model::tissue_weight(from[0], from[1], from[2]);
        for (std::size_t channel = 0; channel < RGB_BYTES; ++channel) {
            const double e = double(made[channel]) - double(from[channel]);
            score.squared_error += double(weight) * e * e;
        }
        score.values += RGB_BYTES * weight;
    }
    return score;
}
} // namespace

bool Encoder_t::score_finest_tile (std::uint32_t column, std::uint32_t row, std::span<const std::uint8_t> pixels, Encoded& result)
{
    const std::size_t tile_index = std::size_t{row} * _layers.front().tiles_across + column;
    TileScores& scores = _finest_scores[tile_index];
    // RTM Encode_34: a tile scored on the device stays in its slot, where its batch's pick reads it.
    const bool is_on_device = _device_tiles && score_wanted({.depth = 0, .row = row, .column = column}, NO_SAMPLE) == TileScore::SCORED;
    std::vector<std::uint8_t> decoded_rgb, source_rgb;
    if (is_on_device) {
        scores.decoded = Fidelity::Score {.squared_error = double(*result.squared), .values = std::size_t{RECUT_TILE} * RECUT_TILE * RGB_BYTES};
        scores.tissue_decoded = *result.tissue;
    } else {
        // 1. The tile as decoded, scored against its source. RTM Encode_34: the device's decode of the tile (its
        //    encoder's reconstruction, equal to dav1d's) and its exact squared error where the device made them; dav1d
        //    and Fidelity::score otherwise, the CPU fallback.
        decoded_rgb = !result.decoded.empty() ? std::move(result.decoded)
                                              : decoded_focus(result.stream, "finest-layer tile (" + std::to_string(column) + ", " + std::to_string(row) + ")");
        source_rgb = !result.source.empty() ? std::move(result.source) : rgb_of(focus_pixels(pixels));
        scores.decoded = result.squared ? Fidelity::Score {.squared_error = double(*result.squared), .values = decoded_rgb.size()}
                                        : Fidelity::score(decoded_rgb, source_rgb, RECUT_TILE);
        scores.tissue_decoded = tissue_error(decoded_rgb, source_rgb);
        const std::array<Fidelity::Score*, 1> decoded_score {&scores.decoded};
        add_ssim(decoded_rgb, source_rgb, decoded_score);
    }
    if (_model.onnx.empty() || !_has_inference) return false;   // no model, or a caller's model with no inference
    // 2. RTM Encode_29: the tile kept in its own slot, charged, until its batch's run is made; on the device, its slot
    //    holds it.
    if (!is_on_device) {
        charge(std::int64_t(decoded_rgb.size() + source_rgb.size()));
        _finest_decoded[tile_index] = std::move(decoded_rgb);
        _finest_source[tile_index] = std::move(source_rgb);
    }
    _finest_tiles_scoring.fetch_add(1);
    const std::size_t batch = tile_index / _batch_tiles;
    const bool is_batch_complete = _batch_tiles_left[batch].fetch_sub(1) == 1;
    if (!is_batch_complete) return is_on_device;   // another tile of the batch is still to come
    // 3. The tile that completes its batch makes the batch's run: the batch's decoded tiles moved out of their slots
    //    into one buffer back to back, each slot freed as it is copied, and the run handed to the inference; on the
    //    device, their slots.
    auto run = std::make_shared<InferenceRun>();
    run->first_index = batch * _batch_tiles;
    run->tiles = static_cast<std::uint32_t>(std::min<std::size_t>(_batch_tiles, _finest_scores.size() - run->first_index));
    const std::uint32_t across = _layers.front().tiles_across;
    for (std::size_t batch_tile = run->first_index; batch_tile < run->first_index + run->tiles; ++batch_tile) {
        if (is_on_device) {   // each tile's slot, which holds it until the pick lets it go (finish_finest_tile)
            run->slots.push_back(_layers[0].rows[batch_tile / across].device_slots[batch_tile % across]);
            continue;
        }
        run->decoded.insert(run->decoded.end(), _finest_decoded[batch_tile].begin(), _finest_decoded[batch_tile].end());
        std::vector<std::uint8_t>().swap(_finest_decoded[batch_tile]);
    }
    charge(-std::int64_t(run->decoded.size()));   // the slots' decoded tiles, now the run's, which charges them again
    issue_run(run);
    return is_on_device;
}

// RTM Encode_25 (ScoreOnce_45.5): SSIM through ONNX Runtime, the tiles of one stage or more in one run.
void Encoder_t::add_ssim (std::span<const std::uint8_t> images, std::span<const std::uint8_t> sources,
                          std::span<Fidelity::Score* const> scores) const
{
#if IRIS_SLIDE_ONNX_RUNTIME
    if (!_ssim) return;
    std::vector<double> sums(scores.size());
    _ssim->sums(images, sources, sums);
    for (std::size_t tile = 0; tile < scores.size(); ++tile) {
        scores[tile]->ssim_sum += sums[tile];
        scores[tile]->ssim_windows += _ssim->windows();
    }
#else
    static_cast<void>(images);
    static_cast<void>(sources);
    static_cast<void>(scores);
#endif
}

// RTM Encode_23, Encode_25, Encode_29: a finest tile scored with the model and as drawn with the
// codebook, its indices picked and coded, from its run's corrections; the last tile scored lets the
// encode seal.
void Encoder_t::finish_finest_tile (const std::shared_ptr<InferenceRun>& run, std::uint32_t tile) noexcept
{
    // 1. The tile scored, unless the encode has stopped.
    const std::size_t tile_index = run->first_index + tile;
    try {
        if (_phase.load() == Phase::ACTIVE) score_with_model(*run, tile);
    } catch (const std::exception& error) {
        fail(std::string("finest-layer tile ") + std::to_string(tile_index) + " was not scored: " + error.what());
    }
    // 2. The tile's source is not needed again, and goes now (on the device, the pick's hold on its slot); the run's
    //    last tile lets go of the run's charge.
    charge(-std::int64_t(_finest_source[tile_index].size()));
    std::vector<std::uint8_t>().swap(_finest_source[tile_index]);
    const std::uint32_t across = _layers.front().tiles_across;
    if (!run->slots.empty()) let_go_of_pixels({.depth = 0, .row = static_cast<std::uint32_t>(tile_index / across), .column = static_cast<std::uint32_t>(tile_index % across)});
    const bool is_last_of_run = run->tiles_unscored.fetch_sub(1) == 1;
    if (is_last_of_run) charge(-run->charged_bytes);
    // 3. The last finest tile scored lets the encode seal, once every row is written (step).
    const bool is_last_scoring = _finest_tiles_scoring.fetch_sub(1) == 1;
    if (is_last_scoring) advance();
}

void Encoder_t::score_with_model (const InferenceRun& run, std::uint32_t tile)
{
    const std::size_t tile_index = run.first_index + tile, tile_values = Model::tile_bytes(RECUT_TILE);
    if (run.is_coded) {   // RTM Encode_39: the scores as the device summed them, its entries coded here
        TileScores& scores = _finest_scores[tile_index];
        scores.model = Fidelity::Score {.squared_error = double(run.model_squared[tile]), .values = tile_values};
        scores.drawn = Fidelity::Score {.squared_error = double(run.drawn_squared[tile]), .values = tile_values};
        scores.tissue_model = Fidelity::Score {.squared_error = run.model_tissue_squared[tile], .values = run.tissue_weight[tile]};
        scores.tissue_drawn = Fidelity::Score {.squared_error = run.drawn_tissue_squared[tile], .values = run.tissue_weight[tile]};
        const std::size_t cells = Model::cells_of(RECUT_TILE);
        const auto first = run.indices.begin() + static_cast<std::ptrdiff_t>(tile * cells);
        CodedTile coded = code_indices(*_codebook, std::vector<std::uint16_t>(first, first + static_cast<std::ptrdiff_t>(cells)), CIPHER_LANES_DEFAULT);
        coded.indices.clear();   // scored; the lanes alone are kept
        _coded_tiles[tile_index] = std::move(coded);
        return;
    }
    const auto decoded = std::span<const std::uint8_t>(run.decoded).subspan(tile * tile_values, tile_values);
    const auto corrections = std::span<const float>(run.corrections).subspan(tile * tile_values, tile_values);
    const std::vector<std::uint8_t>& source = _finest_source[tile_index];
    TileScores& scores = _finest_scores[tile_index];
    // 1. RTM Encode_25 (DrawnOnce_45.24): each stage's PSNR scored as its values are drawn: with the model, then, given
    //    a codebook, with the indices picked and coded for the tile, whose lanes alone are kept.
    scores.model = drawn_score(decoded, corrections, nullptr, {}, source, RECUT_TILE);
    scores.tissue_model = tissue_error(drawn_tile(decoded, corrections, nullptr, {}, RECUT_TILE), source);
    std::vector<std::uint16_t> indices;
    if (_codebook) {
        CodedTile coded = code_tile(*_codebook, corrections, decoded, source, RECUT_TILE, _cipher.codebook_lambda, CIPHER_LANES_DEFAULT);
        scores.drawn = drawn_score(decoded, corrections, &_codebook->fitted, coded.indices, source, RECUT_TILE);
        scores.tissue_drawn = tissue_error(drawn_tile(decoded, corrections, &_codebook->fitted, coded.indices, RECUT_TILE), source);
        indices = std::move(coded.indices);   // scored; the lanes alone are kept
        _coded_tiles[tile_index] = std::move(coded);
    }
    if (!_cipher.log_ssim) return;
    // 2. The drawn tiles themselves are made only for SSIM, the stages one after another so their SSIM is one run.
    std::vector<std::uint8_t> drawn = drawn_tile(decoded, corrections, nullptr, {}, RECUT_TILE), sources(source);
    std::vector<Fidelity::Score*> ssim_of {&scores.model};
    if (_codebook) {
        const std::vector<std::uint8_t> with_codebook = drawn_tile(decoded, corrections, &_codebook->fitted, indices, RECUT_TILE);
        drawn.insert(drawn.end(), with_codebook.begin(), with_codebook.end());
        sources.insert(sources.end(), source.begin(), source.end());
        ssim_of.push_back(&scores.drawn);
    }
    add_ssim(drawn, sources, ssim_of);
}

// RTM Encode_22: the slide's cipher laid down by the encode's own Builder after the tiles and before
// the tile table that points at it, so the slide is written and sealed once with its cipher (D33):
// FILE_REVISION stays 0, and no reader sees the slide without it. Its CIPHER block's offset, or
// NULL_OFFSET for a slide without a model.
Iris::File::Offset Encoder_t::lay_down_cipher ()
{
    if (_model.onnx.empty()) return Iris::File::constants::NULL_OFFSET;   // no model: the slide is sealed without a cipher
    // 1. Given a codebook: its fp16 values as IFE stores them, and each finest tile's coded lanes, row-major.
    std::vector<std::uint8_t> codebook_bytes;
    std::vector<Iris::File::CipherTileLanes> tile_lanes;
    Iris::File::CipherCodebookInfo codebook_info {};
    if (_codebook) {
        const auto& halves = _codebook->fitted.values;
        codebook_bytes.resize(halves.size() * sizeof(std::uint16_t));   // little-endian, as IFE stores it
        for (std::size_t value = 0; value < halves.size(); ++value)
            Iris::File::store<std::uint16_t>(&codebook_bytes[value * sizeof(std::uint16_t)], halves[value]);
        tile_lanes.reserve(_coded_tiles.size());
        for (const CodedTile& tile : _coded_tiles) tile_lanes.emplace_back(tile.lanes);
        codebook_info = {.k = _codebook->fitted.entries, .d = Codebook::VALUES,
                         .role = Iris::File::constants::CodebookRoles::CODEBOOK_ROLE_ADDED_AFTER_MODEL,
                         .dtype = Iris::File::constants::CodebookDtypes::CODEBOOK_FP16, .multiplier = 1.F, .values = codebook_bytes,
                         .precision = _codebook->fitted.precision, .frequencies = _codebook->fitted.frequencies, .tiles = tile_lanes};
    }
    // 2. One entry, for the finest layer alone, with the model and the codebook, appended by IFE's Builder.
    const auto layer = static_cast<std::uint16_t>(finest_ife_layer());
    const Iris::File::CipherEntryInfo entry {.firstLayer = layer, .lastLayer = layer,
                                             .contract = Iris::File::constants::ModelContracts::MODEL_CONTRACT_RGB_CORRECTIONS,
                                             .model = _model.onnx, .codebook = _codebook ? &codebook_info : nullptr};
    throw_if_failed(_builder.append_cipher(std::span(&entry, 1), _cipher_run));   // IFE's failure as IFE returned it (D12)
    return _cipher_run.at;
}

Iris::Extent Encoder_t::ife_extent () const
{
    // The written layers, lowest resolution first; the lowest has scale 1 and each above it is
    // layer_step times larger. RTM Encode_17: the slide's width and height are its size at the
    // highest-resolution layer, the source's own (_layers.front()), as IFE defines X_EXTENT and
    // Y_EXTENT (decided 2026-11-29).
    std::vector<const Layer*> written;
    for (auto layer = _layers.rbegin(); layer != _layers.rend(); ++layer)
        if (layer->is_written) written.push_back(&*layer);
    Iris::Extent extent {.width  = static_cast<std::uint32_t>(_layers.front().size.width),
                         .height = static_cast<std::uint32_t>(_layers.front().size.height)};
    float scale = 1.f;
    for (std::size_t ife_layer = 0; ife_layer < written.size(); ++ife_layer, scale *= float(_desc.layer_step))
        extent.layers.push_back({.xTiles = written[ife_layer]->tiles_across, .yTiles = written[ife_layer]->tiles_down, .scale = scale,
                                 .downsample = float(std::pow(double(_desc.layer_step), double(written.size() - 1 - ife_layer)))});
    return extent;
}

void Encoder_t::advance () noexcept
{
    // 1. The request is counted, then the claim tried; a thread that finds it claimed leaves the request and moves on.
    _advance_requests.fetch_add(1);
    const bool is_claimed_elsewhere = _advance_claimed.exchange(true);
    if (is_claimed_elsewhere) return;                // the claimant will see the request
    // 2. The claimant steps until no request is left: it clears the requests, steps, releases the claim, and takes it
    //    again only for a request that came in meanwhile.
    for (;;) {
        _advance_requests.store(0);
        try {
            const bool is_active = _phase.load() == Phase::ACTIVE;
            if (is_active) step();
        } catch (const std::exception& error) {
            fail(error.what());
        }
        _advance_claimed.store(false);
        // A request that arrived after the store is taken here, unless another thread claimed it.
        if (_advance_requests.load() == 0) return;
        const bool is_reclaimed_elsewhere = _advance_claimed.exchange(true);
        if (is_reclaimed_elsewhere) return;
    }
}

bool Encoder_t::is_base_row_admitted () const noexcept
{
    if (_next_base_row >= _layers[0].tiles_down) return false;
    // With no row in flight, no memory will be freed without this one: it is read whatever the
    // limit, so an encode always progresses. Otherwise the row, with the reserve beside it, must fit
    // under the working set, or under the budget where that is lower.
    const std::uint64_t resident = std::uint64_t(std::max<std::int64_t>(0, _resident_bytes.load()));
    // RTM Encode_11: under memory pressure the budget falls toward the slide's least (D26).
    const std::uint64_t limit = std::min({pressured_budget(_budget, _least_needed, _pressure), _working_set, device_tiles_bytes()});
    return _base_rows_in_flight == 0 || resident + row_charge(0) + _reserved <= limit;
}

void Encoder_t::read_pressure () noexcept
{
    const auto now = std::chrono::steady_clock::now();
    if (now - _pressure_read_at < MEMORY_PRESSURE_INTERVAL) return;
    _pressure = _pressure_probe();
    _pressure_read_at = now;
}

void Encoder_t::step ()
{
    read_pressure();
    // 1. Write every row that is done, in schedule order (D24): writing a base row ends its flight.
    while (_next_row_to_write < _schedule.size() &&
           _layers[_schedule[_next_row_to_write].depth].rows[_schedule[_next_row_to_write].row].stage.load() == Row::Stage::DONE)
        write(_schedule[_next_row_to_write++]);
    // 2. Then start base rows as the working set allows. After the writes, so the step that ends the last row in
    //    flight starts the next itself: every tile above the base is made inline by the worker that completes its
    //    window (make_tile), so no other task would call advance() again to start it.
    while (is_base_row_admitted()) start_base_row(_next_base_row++);
    // 3. RTM Encode_29: the slide is sealed once every row is written and every finest tile handed to the inference
    //    is scored too.
    if (_next_row_to_write == _schedule.size() && _finest_tiles_scoring.load() == 0) finish();
}

/// A base row's tiles go to the pool as tasks, one per tile; the pool's lock-free queue hands each to
/// one worker, which makes the whole tile on its own thread: the source's tile read (the source decodes
/// and re-cuts its frames) and compressed, and then each tile above that it completes, reduced and
/// compressed (base_tile_task, make_tile).
void Encoder_t::start_base_row (std::uint32_t base_row)
{
    Row& row = _layers[0].rows[base_row];
    row.stage.store(Row::Stage::WORKING);
    ++_base_rows_in_flight;
    charge(std::int64_t(row_charge(0)));
    if (!_frames) {
        for (std::uint32_t column = 0; column < _layers[0].tiles_across; ++column)
            issue([this, base_row, column] { base_tile_task(base_row, column); });
        return;
    }
    // RTM Encode_13: the frame rows this tile row needs and no earlier row issued, each frame a task; every tile
    // row those frames reach is made white and counted first, so a task only ever writes into a prepared tile.
    const LayerSize size = _layers[0].size;
    const std::uint64_t top = std::uint64_t{base_row} * RECUT_TILE, bottom = std::min<std::uint64_t>(top + RECUT_TILE, size.height);
    const auto first_frame_row = static_cast<std::uint32_t>(top / _frames->frame_rows);
    const auto last_frame_row = static_cast<std::uint32_t>((bottom - 1) / _frames->frame_rows);
    const std::uint64_t reach = std::min<std::uint64_t>(std::uint64_t{last_frame_row + 1} * _frames->frame_rows, size.height);
    const auto last_tile_row = static_cast<std::uint32_t>((reach - 1) / RECUT_TILE);
    while (_base_rows_prepared <= std::max(base_row, last_tile_row)) prepare_base_row(_base_rows_prepared++);
    for (std::uint32_t frame_row = std::max(first_frame_row, _next_frame_row); frame_row <= last_frame_row; ++frame_row) {
        if (_device_tiles) {   // RTM Encode_34: the row decoded into the device's tiles, a batch at a time
            issue([this, frame_row] { write_frame_row(frame_row); });
            continue;
        }
#if IRIS_SLIDE_VIDEO_EXT
        if (_video && _video->decodes_frames()) {   // RTM Decode_17: the row decoded on the vulkan tier's device
            issue([this, frame_row] { decode_frame_row_on_video(frame_row); });
            continue;
        }
#endif
        for (std::uint32_t frame_column = 0; frame_column < _frames->frames_across; ++frame_column)
            issue([this, frame_column, frame_row] { frame_task(frame_column, frame_row); });
    }
    _next_frame_row = std::max(_next_frame_row, last_frame_row + 1);
    // The row's own share of each count: none of its tiles is made before the row is started.
    Row& started = _layers[0].rows[base_row];
    for (std::uint32_t column = 0; column < _layers[0].tiles_across; ++column) {
        const bool is_complete = started.frames_left[column].fetch_sub(1) == 1;
        if (is_complete) issue([this, base_row, column] { base_tile_task(base_row, column); });
    }
}

std::uint32_t Encoder_t::slot_of (std::span<const std::uint8_t> pixels)
{
    const std::uint32_t slot = _arena->claim();
    const std::span<std::uint8_t> rgb = _arena->at(slot);
    for (std::size_t p = 0; p < std::size_t{RECUT_TILE} * RECUT_TILE * _planes; ++p) std::memcpy(&rgb[p * RGB_BYTES], &pixels[p * RGBA_BYTES], RGB_BYTES);
    return slot;
}

void Encoder_t::encode_tile (const TilePlace& tile, std::uint32_t slot, std::span<const std::uint8_t> pixels, std::uint32_t sample)
{
    if (_device_tiles) {   // RTM Encode_35: its completion goes on in encoded()
        submit_device_tile(tile, slot, sample);
        return;
    }
#if IRIS_SLIDE_VIDEO_EXT
    if (_video) {   // RTM Encode_40: every tile of the vulkan tier's one-plane AV1 encode; its completion goes on in encoded()
        submit_video_tile(tile, slot, pixels, sample);
        return;
    }
#endif
    Encoded result;
    {
        if (tile.depth == 0 && slot != NO_SLOT && _desc.encoding == TILE_ENCODING_AV1 && _planes == 1) {
            // RTM Encode_35: a one-plane base tile encoded from its RGB24 slot.
            const std::span<const std::uint8_t> rgb = _arena->at(slot).first(std::size_t{RECUT_TILE} * RECUT_TILE * RGB_BYTES);
            const std::vector<std::uint8_t> bytes = encode_av1_tile(std::span(&rgb, 1), _desc.quality, _desc.effort, Iris::FORMAT_R8G8B8);
            result.stream = Iris::Copy_strong_buffer_from_data(bytes.data(), bytes.size());
        } else {
            result.stream = compress_tile(_context, _desc.encoding, pixels, _planes, _desc.quality, *_desc.subsampling, _desc.effort);
        }
    }
    if (!result.stream) result.error = std::string("did not compress as ") + tile_encoding_name(_desc.encoding);
    encoded(tile, slot, sample, std::move(result));
}

void Encoder_t::submit_device_tile (const TilePlace& tile, std::uint32_t slot, std::uint32_t sample)
{
    // Precondition: the parent build's tier holds the tiles; encode_tile calls this only then.
    // The completion, on the device's thread, only queues the rest on the pool, under the guard's lock, as the
    // inference's completions do; nothing waits for the device. The stream's buffer and the pixels' copy out of the
    // device's memory (DeviceTiles_47.8) are the worker's, so the device's thread moves on to its next batch. One shared
    // bundle keeps the pool task's closure small (the pool holds its tasks inline).
    if (!_device_tiles) {
        fail("tile (" + std::to_string(tile.depth) + ", " + std::to_string(tile.row) + ", " + std::to_string(tile.column) +
             ") was handed to the device hooks, which this encode does not hold");
        return;
    }
    // RTM Encode_34: read in its slot; its pixels come back only where score_wanted asks
    const TileScore score = score_wanted(tile, sample);
    const Result handed = _device_tiles->encode(slot, _qindex, score, [guard = _completion_guard, tile, sample, slot, score](Result result, TileEncoded encoded) {
        if_alive(*guard, [&result, &encoded, tile, sample, slot, score](Encoder_t& alive) {
            auto delivered = std::make_shared<std::pair<Result, TileEncoded>>(std::move(result), std::move(encoded));
            alive.issue([encoder = &alive, tile, slot, sample, score, delivered] {
                encoder->on_device_encoded(tile, slot, sample, score, delivered->first, delivered->second);
            });
        });
    });
    // Refused: no completion comes, so the tile ends here with the device's reason, as a failed encode does.
    if (handed.failed()) encoded(tile, slot, sample, Encoded {.error = "the device's tiles refused its encode: " + handed.message});
}

void Encoder_t::on_device_encoded (const TilePlace& tile, std::uint32_t slot, std::uint32_t sample, TileScore score, const Result& outcome,
                                   TileEncoded& delivered)
{
    Encoded result {.stream = Iris::Copy_strong_buffer_from_data(delivered.stream.data(), delivered.stream.size()),
                    .error = outcome.failed() ? "the device's tile encode failed: " + outcome.message : std::string()};   // named though the device names nothing
    if (score != TileScore::NONE && result.error.empty()) {
        result.squared = delivered.squared;
        result.tissue = Fidelity::Score {.squared_error = delivered.tissue_squared, .values = delivered.tissue_weight};
    }
    const std::span<const std::uint8_t> pixels = delivered.pixels.pixels;   // its source, then its reconstruction
    constexpr std::size_t TILES_HELD = 2;
    if (!pixels.empty()) {
        const auto tile_bytes = std::ptrdiff_t(pixels.size() / TILES_HELD);
        result.source.assign(pixels.begin(), pixels.begin() + tile_bytes);
        result.decoded.assign(pixels.begin() + tile_bytes, pixels.end());
    }
    delivered.pixels = {};   // the device's memory let go before the tile's work
    encoded(tile, slot, sample, std::move(result));
}

#if IRIS_SLIDE_VIDEO_EXT
void Encoder_t::submit_video_tile (const TilePlace& tile, std::uint32_t slot, std::span<const std::uint8_t> pixels, std::uint32_t sample)
{
    // The completion, on the video encoder's thread, only queues the rest on the pool, under the guard's lock, as the
    // device's completions do; the tile's slot stays claimed until finish_tile, after encoded(), so the GPU reads it whole.
    // The stream the tier wrote is the tile's, handed on with no copy. RTM Encode_45: a finest tile's or a sample's
    // reconstruction, the picture its encode reconstructed, which equals a viewer's decode of its stream, is turned into its
    // decoded RGB by the worker, in place of decoding the stream again (score_finest_tile, finish_sample).
    const bool is_scored = tile.depth == 0 || sample != NO_SAMPLE;
    auto on_encoded = [guard = _completion_guard, tile, slot, sample, is_scored](Iris::Buffer stream, Iris::Buffer reconstruction, Iris::Result result) {
        if_alive(*guard, [&stream, &reconstruction, &result, tile, slot, sample, is_scored](Encoder_t& encoder) {
            auto delivered = std::make_shared<Encoded>();
            if (result.failed()) delivered->error = std::move(result.message);
            else delivered->stream = std::move(stream);
            Iris::Buffer picture = is_scored && result.succeeded() ? std::move(reconstruction) : nullptr;
            encoder.issue([encoder = &encoder, tile, slot, sample, delivered, picture] {
                encoder->on_video_encoded(tile, slot, sample, std::move(*delivered), picture);
            });
        });
    };
    if (slot != NO_SLOT) {   // a base tile, or a sample, read by the GPU where it lies in the arena
        // RTM Encode_42 (D49 amended 2026-12-18): a base tile every frame of which the device decoded is read from the
        // arena's device copy, so its pixels do not cross PCIe again; a sample, or a tile some pixel of which the CPU wrote,
        // from the host's.
        const bool is_on_device = tile.depth == 0 && sample == NO_SAMPLE && _frames && _video->decodes_frames() &&
                                  !_layers[0].rows[tile.row].cpu_pixels[tile.column].load();
        if (is_on_device) _tiles_read_on_device.fetch_add(1);
        _video->encode_arena(_arena->offset(slot), Iris::FORMAT_R8G8B8, _qindex,
                             is_on_device ? VideoExt::TileResidence::DEVICE : VideoExt::TileResidence::HOST, std::move(on_encoded));
    } else {
        _video->encode_pixels(pixels, Iris::FORMAT_R8G8B8A8, _qindex, std::move(on_encoded));
    }
}
#endif

#if IRIS_SLIDE_VIDEO_EXT
void Encoder_t::on_video_encoded (const TilePlace& tile, std::uint32_t slot, std::uint32_t sample, Encoded&& delivered, const Iris::Buffer& picture)
{
    try {
        if (picture) {
            delivered.decoded.resize(std::size_t{RECUT_TILE} * RECUT_TILE * RGB_BYTES);
            nv12_to_pixels({static_cast<const std::uint8_t*>(picture->data()), picture->size()}, RECUT_TILE, Iris::FORMAT_R8G8B8,
                           delivered.decoded);
        }
    } catch (const std::exception& refused) {
        delivered.decoded.clear();
        delivered.error = std::string("the tile's reconstruction did not convert: ") + refused.what();
    }
    encoded(tile, slot, sample, std::move(delivered));
}
#endif

TileScore Encoder_t::score_wanted (const TilePlace& tile, std::uint32_t sample) const noexcept
{
    if (sample != NO_SAMPLE) return TileScore::SCORED_WITH_PIXELS;   // the model trains on its decode
    if (tile.depth != 0) return TileScore::NONE;
    return is_picked_on_device() ? TileScore::SCORED : TileScore::SCORED_WITH_PIXELS;
}

bool Encoder_t::is_picked_on_device () const noexcept
{
    return !_cipher.log_ssim && (_model.onnx.empty() || !_has_inference || bool(_device_code));
}

void Encoder_t::encoded (const TilePlace& tile, std::uint32_t slot, std::uint32_t sample, Encoded&& result) noexcept
{
    if (sample != NO_SAMPLE) finish_sample(sample, slot, std::move(result));
    else finish_tile(tile, slot, std::move(result));
}

void Encoder_t::append_stream (const TilePlace& tile, const Buffer& stream)
{
    if (_ordered_write) {   // the stream held for write(), charged at its size
        charge(std::int64_t(stream->size()) - std::int64_t(_tile_bytes));
        return;
    }
    const Layer& layer = _layers[tile.depth];
    const std::uint32_t per_step = reductions_per_step(_desc.layer_step);
    const auto ife_layer = static_cast<std::uint32_t>((_layers.size() - 1) / per_step - tile.depth / per_step);
    _builder.append_tile(ife_layer, tile.row * layer.tiles_across + tile.column, static_cast<const BYTE*>(stream->data()), stream->size(), z_planes());
    _tiles_written.fetch_add(1);
    charge(-std::int64_t(_tile_bytes));   // the row's stream room, unused: the stream is in the file already
}

void Encoder_t::finish_tile (const TilePlace& tile, std::uint32_t slot, Encoded&& result) noexcept
{
    if (_arena && slot != NO_SLOT) _arena->release(slot);   // a device's slot goes with the tile's pixels (let_go_of_pixels)
    const auto [depth, row_index, column] = tile;
    std::vector<TilePlace> ready;
    try {
        if (!result.error.empty()) throw std::runtime_error("tile (" + std::to_string(column) + ", " + std::to_string(row_index) + ") of layer " +
                                                            std::to_string(depth) + " did not encode: " + result.error);
        if (_phase.load() != Phase::ACTIVE) return;
        Row& row = _layers[depth].rows[row_index];
        Buffer& written = row.streams[column];
        written = result.stream;
        append_stream(tile, written);
        // RTM Encode_34: a finest tile scored on the device keeps its slot for its batch's pick, which lets it go.
        bool is_held_for_pick = false;
        if (depth == 0) {
            is_held_for_pick = score_finest_tile(column, row_index, row.pixels[column], result);
        }
        if (!_ordered_write) written = nullptr;   // in the file already
        // 5. and 6. of make_tile: the tile lets go of its pixels and ticks the tiles above it.
        if (!is_held_for_pick) let_go_of_pixels(tile);
        if (depth + 1 < _layers.size())
            for_each_reader(tile, [this, &ready](const TilePlace& reader) {
                const bool is_window_complete = _layers[reader.depth].rows[reader.row].sources_left[reader.column].fetch_sub(1) == 1;
                if (is_window_complete) ready.push_back(reader);
            });
    } catch (const std::exception& failure) {
        fail(failure.what());
        return;
    }
    count_tile_made(depth, row_index);
    // Each tile above this one completed is made now, on this worker, as base_tile_task does.
    while (!ready.empty()) {
        const TilePlace next = ready.back();
        ready.pop_back();
        if (!make_tile(next, ready)) return;
    }
}

void Encoder_t::prepare_base_row (std::uint32_t base_row)
{
    // White and opaque where no frame writes (beyond the slide), as recut_tile makes it; each tile counts the frames
    // under it, plus one for its row's start.
    const LayerSize size = _layers[0].size;
    Row& row = _layers[0].rows[base_row];
    row.frames_left = std::vector<std::atomic<std::uint32_t>>(_layers[0].tiles_across);
    const std::uint64_t top = std::uint64_t{base_row} * RECUT_TILE, bottom = std::min<std::uint64_t>(top + RECUT_TILE, size.height);
    const std::uint64_t frames_down = (bottom - 1) / _frames->frame_rows - top / _frames->frame_rows + 1;
    row.rgb_slots.assign(_layers[0].tiles_across, NO_SLOT);
#if IRIS_SLIDE_VIDEO_EXT
    row.cpu_pixels = std::vector<std::atomic<bool>>(_layers[0].tiles_across);
#endif
    for (std::uint32_t column = 0; column < _layers[0].tiles_across; ++column) {
        if (_arena) {   // DeviceTiles_47.8: the device whitens a tile's slot as its first frame's piece claims it
            row.rgb_slots[column] = _arena->claim();
            std::ranges::fill(_arena->at(row.rgb_slots[column]), WHITE);
        }
        const std::uint64_t left = std::uint64_t{column} * RECUT_TILE, right = std::min<std::uint64_t>(left + RECUT_TILE, size.width);
        const std::uint64_t frames_across = (right - 1) / _frames->frame_columns - left / _frames->frame_columns + 1;
        row.frames_left[column].store(static_cast<std::uint32_t>(frames_across * frames_down + 1));
#if IRIS_SLIDE_VIDEO_EXT
        // RTM Encode_42: a tile past the slide's edge holds white the CPU wrote, which no frame's decode covers
        row.cpu_pixels[column].store(right - left < RECUT_TILE || bottom - top < RECUT_TILE);
#endif
    }
}

std::vector<FramePiece> Encoder_t::pieces_of (std::uint32_t frame_column, std::uint32_t frame_row) const
{
    const LayerSize size = _layers[0].size;
    const std::uint32_t columns = _frames->frame_columns, rows = _frames->frame_rows;
    const std::uint64_t x0 = std::uint64_t{frame_column} * columns, x1 = std::min<std::uint64_t>(x0 + columns, size.width);
    const std::uint64_t y0 = std::uint64_t{frame_row} * rows, y1 = std::min<std::uint64_t>(y0 + rows, size.height);
    std::vector<FramePiece> pieces;
    if (x0 >= x1 || y0 >= y1) return pieces;   // a frame wholly beyond the slide covers no tile
    for (std::uint64_t ty = y0 / RECUT_TILE; ty <= (y1 - 1) / RECUT_TILE; ++ty)
        for (std::uint64_t tx = x0 / RECUT_TILE; tx <= (x1 - 1) / RECUT_TILE; ++tx) {
            const std::uint64_t left = std::max(x0, tx * RECUT_TILE), right = std::min(x1, tx * RECUT_TILE + RECUT_TILE);
            const std::uint64_t top = std::max(y0, ty * RECUT_TILE), bottom = std::min(y1, ty * RECUT_TILE + RECUT_TILE);
            pieces.push_back({.tile = static_cast<std::uint32_t>(ty * _layers[0].tiles_across + tx),
                              .frame_x = static_cast<std::uint32_t>(left - x0), .frame_y = static_cast<std::uint32_t>(top - y0),
                              .tile_x = static_cast<std::uint32_t>(left - tx * RECUT_TILE), .tile_y = static_cast<std::uint32_t>(top - ty * RECUT_TILE),
                              .width = static_cast<std::uint32_t>(right - left), .height = static_cast<std::uint32_t>(bottom - top)});
        }
    return pieces;
}

namespace {
/// Copies @p piece's rectangle of @p frame (interleaved RGB8, @p frame_columns wide) into the RECUT_TILE-wide plane at @p tile, a line at a time.
void copy_piece_rows (const FramePiece& piece, std::span<const std::uint8_t> frame, std::uint32_t frame_columns, std::uint8_t* tile) noexcept
{
    for (std::uint32_t y = 0; y < piece.height; ++y)
        std::memcpy(tile + (std::size_t{piece.tile_y + y} * RECUT_TILE + piece.tile_x) * RGB_BYTES,
                    frame.data() + (std::size_t{piece.frame_y + y} * frame_columns + piece.frame_x) * RGB_BYTES, std::size_t{piece.width} * RGB_BYTES);
}
} // namespace

void Encoder_t::count_frame (std::uint32_t frame_column, std::uint32_t frame_row) noexcept
{
    // 3. of frame_task: each tile this frame completes is made now, on this worker (base_tile_task), as a per-tile read would be.
    const std::uint32_t across = _layers[0].tiles_across;
    for (const FramePiece& piece : pieces_of(frame_column, frame_row)) {
        const bool is_complete = _layers[0].rows[piece.tile / across].frames_left[piece.tile % across].fetch_sub(1) == 1;
        if (is_complete) base_tile_task(piece.tile / across, piece.tile % across);
    }
}

void Encoder_t::frame_task (std::uint32_t frame_column, std::uint32_t frame_row) noexcept
{
    if (_phase.load() != Phase::ACTIVE) return;
    const std::uint32_t columns = _frames->frame_columns, rows = _frames->frame_rows, across = _layers[0].tiles_across;
    const std::vector<FramePiece> pieces = pieces_of(frame_column, frame_row);
    if (pieces.empty()) return;
    try {
        std::vector<std::uint8_t> rgb;
        for (std::uint32_t plane = 0; plane < _planes; ++plane) {
            // 1. The frame decoded once.
            rgb.resize(std::size_t{columns} * rows * RGB_BYTES);
            _source->decode_frame_rgb(frame_column, frame_row, plane, rgb);
            const std::span<const std::uint8_t> frame = rgb;
            // 2. Its rectangle in each tile it overlaps, a line at a time.
            for (const FramePiece& piece : pieces) {
                std::uint8_t* tile = _arena->at(_layers[0].rows[piece.tile / across].rgb_slots[piece.tile % across]).data() +
                                     std::size_t{plane} * RECUT_TILE * RECUT_TILE * RGB_BYTES;
                copy_piece_rows(piece, frame, columns, tile);
            }
        }
    } catch (const std::exception& error) {
        fail(std::string("frame (") + std::to_string(frame_column) + ", " + std::to_string(frame_row) + ") did not decode: " + error.what());
        return;
    }
#if IRIS_SLIDE_VIDEO_EXT
    // RTM Encode_42: these tiles' pixels are in the arena's host copy alone; count_frame's decrement publishes the mark.
    for (const FramePiece& piece : pieces) _layers[0].rows[piece.tile / across].cpu_pixels[piece.tile % across].store(true);
#endif
    count_frame(frame_column, frame_row);
}

void Encoder_t::write_frame_row (std::uint32_t frame_row) noexcept
{
    // The row's frames handed to the device in batches of its frames_max, their codestreams copied out of the source so no
    // source memory is read after the encoder lets go of it; the worker returns once they are handed over, and each
    // batch's completion goes on (on_frames_written). A frame of another codec than HTJ2K is decoded here.
    if (_phase.load() != Phase::ACTIVE) return;
    const std::uint32_t across = _frames->frames_across, batch_frames = std::max<std::uint32_t>(_device_tiles->frames_max, 1);
    std::vector<std::uint8_t> joined;
    for (std::uint32_t first = 0; first < across; first += batch_frames) {
        auto batch = std::make_shared<FramesOnDevice>();
        batch->frame_row = frame_row;
        try {
            collect_frames(*batch, first, std::min(first + batch_frames, across), joined);
            if (batch->columns.empty()) continue;
            for (std::size_t at = 0; at < batch->columns.size(); ++at) batch->frames.push_back({.codestream = batch->owned[at], .pieces = batch->pieces[at]});
            write_frames(batch);
        } catch (const std::exception& error) {
            fail(std::string("frame row ") + std::to_string(frame_row) + " was not handed to the device's tiles: " + error.what());
            return;
        }
    }
}

void Encoder_t::collect_frames (FramesOnDevice& batch, std::uint32_t first, std::uint32_t end, std::vector<std::uint8_t>& joined)
{
    for (std::uint32_t column = first; column < end; ++column) {
        std::vector<FramePiece> pieces = pieces_of(column, batch.frame_row);
        if (pieces.empty()) continue;
        const std::uint32_t frame_row = batch.frame_row;
        const std::span<const std::uint8_t> codestream = _source->frame_codestream(column, frame_row, 0, joined);
        if (codestream.empty()) {   // a frame of another codec, decoded on the CPU
            if (_device_tiles) issue([this, column, frame_row] { write_frame_pixels(column, frame_row); });
            else issue([this, column, frame_row] { frame_task(column, frame_row); });
            continue;
        }
        batch.columns.push_back(column);
        batch.owned.emplace_back(codestream.begin(), codestream.end());
        batch.pieces.push_back(std::move(pieces));
    }
}

void Encoder_t::write_frame_pixels (std::uint32_t frame_column, std::uint32_t frame_row) noexcept
{
    if (_phase.load() != Phase::ACTIVE) return;
    auto batch = std::make_shared<FramesOnDevice>();
    batch->frame_row = frame_row;
    try {
        batch->pieces.push_back(pieces_of(frame_column, frame_row));
        if (batch->pieces.front().empty()) return;
        batch->columns.push_back(frame_column);
        batch->owned.emplace_back(std::size_t{_frames->frame_columns} * _frames->frame_rows * RGB_BYTES);
        _source->decode_frame_rgb(frame_column, frame_row, 0, batch->owned.front());
        batch->frames.push_back({.rgb = batch->owned.front(), .pieces = batch->pieces.front()});
        write_frames(batch);
    } catch (const std::exception& error) {
        fail(std::string("frame (") + std::to_string(frame_column) + ", " + std::to_string(frame_row) + ") did not reach the device's tiles: " + error.what());
    }
}

void Encoder_t::write_frames (const std::shared_ptr<FramesOnDevice>& batch)
{
    const Result handed = _device_tiles->write_frames(_frames->frame_columns, _frames->frame_rows, batch->frames,
                                                      [guard = _completion_guard, batch](Result result, FramesWritten written) {
                                                          const std::lock_guard lock(guard->mutex);
                                                          if (guard->encoder) guard->encoder->on_frames_written(batch, std::move(result), std::move(written));
                                                      });
    // Refused: no completion comes; the callers name the frames.
    if (handed.failed()) throw std::runtime_error("the device's tiles refused them: " + handed.message);
}

void Encoder_t::on_frames_written (const std::shared_ptr<FramesOnDevice>& batch, Result result, FramesWritten written) noexcept
{
    if (result.failed()) {
        fail(std::string("frame row ") + std::to_string(batch->frame_row) + "'s frames did not reach the device's tiles: " + result.message);
        return;
    }
    // Each written frame's tiles take their slots, then the frame is counted on a worker; a frame the device did not decode
    // is decoded on the CPU and written again as pixels. A tile's slots are set here, on the device's thread, before any
    // of its frames is counted, so the worker that counts its last frame sees them.
    const std::uint32_t across = _layers[0].tiles_across;
    std::size_t at = 0;
    for (std::size_t frame = 0; frame < batch->columns.size(); ++frame) {
        const bool is_written = frame < written.written.size() && written.written[frame] != 0;
        for (const FramePiece& piece : batch->pieces[frame]) {
            const TileSlot slot = at < written.slots.size() ? written.slots[at] : NO_TILE_SLOT;
            ++at;
            if (!is_written) continue;
            if (slot == NO_TILE_SLOT) {
                fail("frame row " + std::to_string(batch->frame_row) + "'s frame " + std::to_string(batch->columns[frame]) + " was written into no tile");
                return;
            }
            _layers[0].rows[piece.tile / across].device_slots[piece.tile % across] = slot;
        }
        const std::uint32_t column = batch->columns[frame], row = batch->frame_row;
        if (is_written) issue([this, column, row] { count_frame(column, row); });
        else issue([this, column, row] { write_frame_pixels(column, row); });
    }
}

#if IRIS_SLIDE_VIDEO_EXT
void Encoder_t::decode_frame_row_on_video (std::uint32_t frame_row) noexcept
{
    // The row's codestreams copied out of the source, so no source memory is read after the worker lets go of it, and each
    // frame's pieces named by their arena bytes; the worker returns once the batch is queued on the tier's thread.
    if (_phase.load() != Phase::ACTIVE) return;
    auto batch = std::make_shared<FramesOnDevice>();
    batch->frame_row = frame_row;
    try {
        std::vector<std::uint8_t> joined;
        collect_frames(*batch, 0, _frames->frames_across, joined);
        if (batch->columns.empty()) return;
        const std::uint32_t across = _layers[0].tiles_across;
        std::vector<VideoExt::ArenaFrame> frames(batch->columns.size());
        for (std::size_t at = 0; at < frames.size(); ++at) {
            frames[at].codestream = batch->owned[at];
            for (const FramePiece& piece : batch->pieces[at]) {
                const std::uint32_t slot = _layers[0].rows[piece.tile / across].rgb_slots[piece.tile % across];
                frames[at].pieces.push_back({.frame_x = piece.frame_x, .frame_y = piece.frame_y, .width = piece.width, .height = piece.height,
                                             .arena_offset = _arena->offset(slot) + (std::size_t {piece.tile_y} * RECUT_TILE + piece.tile_x) * RGB_BYTES,
                                             .arena_pitch = std::size_t {RECUT_TILE} * RGB_BYTES});
            }
        }
        // The completion, on the tier's thread, only queues the rest on the pool, under the guard's lock, as a tile's does.
        _video->decode_frames(_frames->frame_columns, _frames->frame_rows, std::move(frames),
                              [guard = _completion_guard, batch](std::vector<bool> decoded, Iris::Result result) {
            if_alive(*guard, [&decoded, &result, &batch](Encoder_t& encoder) {
                // The outcome handed over whole, as a tile's encode is, so the task carries one pointer.
                auto outcome = std::make_shared<VideoFramesDecoded>(VideoFramesDecoded {.decoded = std::move(decoded), .result = std::move(result)});
                encoder.issue([encoder = &encoder, batch, outcome] { encoder->on_video_frames(*batch, outcome->decoded, outcome->result); });
            });
        });
    } catch (const std::exception& error) {
        fail(std::string("frame row ") + std::to_string(frame_row) + " was not handed to the vulkan tier's device: " + error.what());
    }
}

void Encoder_t::on_video_frames (const FramesOnDevice& batch, const std::vector<bool>& decoded, const Iris::Result& result) noexcept
{
    // A frame the device decoded is counted; one it left, or every frame of a batch it failed, is decoded on the CPU, whose
    // frame_task writes each of its pieces whole over whatever the device's copy left there, then counts it.
    if (result.failed() && !_frame_fallback_kept.test_and_set()) _frame_decode_fallback = result.message;
    for (std::size_t at = 0; at < batch.columns.size(); ++at) {
        const std::uint32_t column = batch.columns[at], row = batch.frame_row;
        const bool is_decoded = result.succeeded() && at < decoded.size() && decoded[at];
        if (!is_decoded) {
            issue([this, column, row] { frame_task(column, row); });
            continue;
        }
        _frames_on_device.fetch_add(1);
        issue([this, column, row] { count_frame(column, row); });
    }
}
#endif

void Encoder_t::base_tile_task (std::uint32_t row, std::uint32_t column) noexcept
{
    // RTM Encode_11 (FreedOnReduce_45.29): the base tile, then each tile above it that its completion readies, and so
    // on up the pyramid, all on this worker: the encode's workers are equals, so generating a tile here costs what
    // queueing it would. A list, so the pyramid's height never deepens the stack (no recursion).
    std::vector<TilePlace> ready {{0, row, column}};
    while (!ready.empty()) {
        const TilePlace tile = ready.back();
        ready.pop_back();
        if (!make_tile(tile, ready)) return;
    }
}

bool Encoder_t::make_tile (const TilePlace& tile, std::vector<TilePlace>& ready) noexcept
{
    const auto [depth, row_index, column] = tile;
    try {
        if (_phase.load() != Phase::ACTIVE) return false;
        Row& row = _layers[depth].rows[row_index];
        std::vector<std::uint8_t>& pixels = row.pixels[column];
        // 1. The scratch this tile holds while it is made, charged for as long as it is held (released by `uncharge` at
        //    scope exit, a throw included); a tile above the base charges its own pixels and stream room now, as a base
        //    row's are charged when it starts (row_charge).
        const std::int64_t scratch = std::int64_t(depth == 0 ? _source->read_scratch_bytes() : 0);   // a reduction's: in _reserved
        charge(scratch);
        struct Uncharge { Encoder_t* encoder; std::int64_t bytes; ~Uncharge() { encoder->charge(-bytes); } } uncharge {this, scratch};
        if (depth > 0) charge(std::int64_t(row_charge(depth) / _layers[depth].tiles_across));
        if (_device_tiles) {
            // 2. RTM Encode_34: a base tile is in its slot already, its frames written there; a tile above the base
            //    is reduced on the device, and on_reduced goes on with it once it is made.
            if (depth > 0) {
                reduce_on_device(tile);
                return true;
            }
        } else if (depth == 0) {
            // 2a. A base tile is read from the source.
            fill_base_tile(tile, pixels);
        } else {
            reduce_tile(tile, pixels);
        }
        made_tile(tile, ready);
    } catch (const std::exception& error) {
        fail(error.what());
        return false;
    }
    return true;
}

void Encoder_t::fill_base_tile (const TilePlace& tile, std::vector<std::uint8_t>& pixels)
{
    // 2a. A base tile is read from the source.
    const auto [depth, row_index, column] = tile;
    pixels.resize(_tile_bytes);
    if (!_frames) {
        _source->read_tile(column, row_index, pixels);
        return;
    }
    // RTM Encode_35: the tile's RGBA, for the pyramid and the model, made from its RGB24 slot
    const std::span<const std::uint8_t> rgb = _arena->at(_layers[depth].rows[row_index].rgb_slots[column]);
    for (std::uint32_t plane = 0; plane < _planes; ++plane)
        rgb8_to_rgba8(rgb.subspan(std::size_t{plane} * RECUT_TILE * RECUT_TILE * RGB_BYTES, std::size_t{RECUT_TILE} * RECUT_TILE * RGB_BYTES),
                      std::span<std::uint8_t>(pixels).subspan(std::size_t{plane} * TILE_BYTES, TILE_BYTES));
}

void Encoder_t::reduce_tile (const TilePlace& tile, std::vector<std::uint8_t>& pixels)
{
    const auto [depth, row_index, column] = tile;
    pixels.resize(_tile_bytes);
    // 2b. A tile above the base is reduced 2x from its window below, each plane on its own: its region gathered
    //     from the same plane of the layer below, reduced, and what lies beyond this layer's extent made white. A
    //     layer step of 4 is two such reductions, through a layer that is reduced from and never written.
    const Layer& below = _layers[depth - 1];
    thread_local std::vector<std::uint8_t> region(std::size_t{REDUCE_REGION} * REDUCE_REGION * RGBA_BYTES);
    for (std::uint32_t plane = 0; plane < _planes; ++plane) {
        gather_region(below.size, column, row_index,
                      [&below, plane](std::uint32_t below_column, std::uint32_t below_row) {
                          return std::span<const std::uint8_t>(below.rows[below_row].pixels[below_column]).subspan(plane * TILE_BYTES, TILE_BYTES);
                      },
                      region);
        const auto plane_pixels = std::span<std::uint8_t>(pixels).subspan(plane * TILE_BYTES, TILE_BYTES);
        reduce_2x(region, plane_pixels);
        whiten_beyond(_layers[depth].size, column, row_index, plane_pixels);
    }
    // 3. Reduced: this tile lets go of its window; each tile whose last reader it was is freed now.
    for_each_source(tile, [this](const TilePlace& source) { let_go_of_pixels(source); });
}

void Encoder_t::made_tile (const TilePlace& tile, std::vector<TilePlace>& ready)
{
    const auto [depth, row_index, column] = tile;
    Row& row = _layers[depth].rows[row_index];
    // 4. A written layer's tile is encoded by encode_tile, the samples' encode too; steps 4 to 6 and the count go on in
    //    finish_tile. On the device it is encoded from its slot; on the CPU from its arena slot where it has one, a base
    //    tile's.
    if (_layers[depth].is_written) {
        std::uint32_t slot = NO_SLOT;
        if (_device_tiles) {
            slot = row.device_slots[column];
        } else if (depth == 0 && _arena) {
            slot = row.rgb_slots[column];
            row.rgb_slots[column] = NO_SLOT;   // finish_tile lets the slot go
        }
        encode_tile(tile, slot, row.pixels[column], NO_SAMPLE);
        return;
    }
    // 5. The tile's own use of its pixels is over; the tiles above that read them hold them still.
    let_go_of_pixels(tile);
    // 6. Tick each tile above whose window holds this one; a tile this completes is made next, on this worker.
    if (depth + 1 < _layers.size())
        for_each_reader(tile, [this, &ready](const TilePlace& reader) {
            const bool is_window_complete = _layers[reader.depth].rows[reader.row].sources_left[reader.column].fetch_sub(1) == 1;
            if (is_window_complete) ready.push_back(reader);
        });
    count_tile_made(depth, row_index);
}

void Encoder_t::reduce_on_device (const TilePlace& tile)
{
    // The window's slots, rows and columns from its first (window_below), in the 4 x 4 the device reads; then the
    // completion, under the guard's lock, goes on with the tile on the pool, or lets the slot go when the encoder is gone.
    const Layer& below = _layers[tile.depth - 1];
    TileReduce job {.first_column = window_below(tile.column, below.tiles_across).first, .first_row = window_below(tile.row, below.tiles_down).first,
                    .below_width = static_cast<std::uint32_t>(below.size.width), .below_height = static_cast<std::uint32_t>(below.size.height),
                    .width = static_cast<std::uint32_t>(_layers[tile.depth].size.width), .height = static_cast<std::uint32_t>(_layers[tile.depth].size.height),
                    .column = tile.column, .row = tile.row};
    job.window.fill(NO_TILE_SLOT);
    for_each_source(tile, [this, &job](const TilePlace& source) {
        job.window[(source.row - job.first_row) * REDUCE_WINDOW_SIDE + (source.column - job.first_column)] = _layers[source.depth].rows[source.row].device_slots[source.column];
    });
    const Result handed = _device_tiles->reduce(job, [guard = _completion_guard, tile](Result result, TileSlot slot) {
        const std::lock_guard lock(guard->mutex);
        Encoder_t* encoder = guard->encoder;
        if (encoder == nullptr) return;   // the device's tiles let the slot go once its work is done
        if (result.failed()) {
            encoder->fail("tile (" + std::to_string(tile.column) + ", " + std::to_string(tile.row) + ") of layer " + std::to_string(tile.depth) +
                          " was not reduced on the device: " + result.message);
            return;
        }
        encoder->issue([encoder, tile, slot] { encoder->on_reduced(tile, slot); });
    });
    if (handed.failed())   // refused: no completion comes
        fail("tile (" + std::to_string(tile.column) + ", " + std::to_string(tile.row) + ") of layer " + std::to_string(tile.depth) +
             " was refused by the device's reduction: " + handed.message);
}

void Encoder_t::on_reduced (const TilePlace& tile, TileSlot slot) noexcept
{
    std::vector<TilePlace> ready;
    try {
        _layers[tile.depth].rows[tile.row].device_slots[tile.column] = slot;   // let go with the tile's pixels (let_go_of_pixels)
        if (_phase.load() != Phase::ACTIVE) return;
        // 3. Reduced: this tile lets go of its window; each tile whose last reader it was is freed now.
        for_each_source(tile, [this](const TilePlace& source) { let_go_of_pixels(source); });
        made_tile(tile, ready);
    } catch (const std::exception& error) {
        fail(error.what());
        return;
    }
    // Each tile above this one completed is made now, on this worker, as base_tile_task does.
    while (!ready.empty()) {
        const TilePlace next = ready.back();
        ready.pop_back();
        if (!make_tile(next, ready)) return;
    }
}

void Encoder_t::let_go_of_pixels (const TilePlace& tile) noexcept
{
    // RTM Encode_11 (FreedOnReduce_45.29): the last holder frees the pixels and uncharges them; on the device, its slot.
    Row& row = _layers[tile.depth].rows[tile.row];
    const bool is_last_holder = row.holders[tile.column].fetch_sub(1) == 1;
    if (!is_last_holder) return;   // a tile above still reads them
    if (_device_tiles) {
        const TileSlot slot = std::exchange(row.device_slots[tile.column], NO_TILE_SLOT);
        if (slot != NO_TILE_SLOT) _device_tiles->release(slot);
    }
    std::vector<std::uint8_t>().swap(row.pixels[tile.column]);
    charge(-std::int64_t(_tile_bytes));
}

void Encoder_t::count_tile_made (std::uint32_t depth, std::uint32_t row_index) noexcept
{
    Row& row = _layers[depth].rows[row_index];
    const bool is_last_of_row = row.tiles_to_make.fetch_sub(1) == 1;
    if (!is_last_of_row) return;                 // another tile of the row is still to be made
    row.stage.store(Row::Stage::DONE);
    advance();
}

void Encoder_t::write (const ScheduledRow& scheduled)
{
    Layer& layer = _layers[scheduled.depth];
    Row& row = layer.rows[scheduled.row];
    // A written layer's streams appended in column order, each released as it is written. IFE numbers written layers
    // from the lowest resolution, and a tile by its index in the layer, row-major.
    if (layer.is_written && _ordered_write) {
        const std::uint32_t per_step = reductions_per_step(_desc.layer_step);
        const auto ife_layer = static_cast<std::uint32_t>((_layers.size() - 1) / per_step - scheduled.depth / per_step);
        for (std::uint32_t column = 0; column < layer.tiles_across; ++column) {
            Buffer& stream = row.streams[column];
            _builder.append_tile(ife_layer, scheduled.row * layer.tiles_across + column,
                                 static_cast<const BYTE*>(stream->data()), stream->size(), z_planes());
            charge(-std::int64_t(stream->size()));
            stream = nullptr;
        }
        _tiles_written.fetch_add(layer.tiles_across);
    }
    // The row's pixels went tile by tile as their last readers were made (let_go_of_pixels); writing frees its streams.
    row.stage.store(Row::Stage::WRITTEN);
    if (scheduled.depth == 0) --_base_rows_in_flight;
}

void Encoder_t::finish ()
{
    // 1. The encode is claimed for sealing, which an interrupt cannot stop halfway.
    auto active = Phase::ACTIVE;
    const bool is_sealing = _phase.compare_exchange_strong(active, Phase::SEALING);
    if (!is_sealing) return;                         // interrupted or failed meanwhile
    // 2. RTM Encode_22: every tile is drawn, so the model's inference, which a caller's trainer may have
    //    built over its own state, goes once no run holds a claim on it: now, or when the last claim is
    //    returned (return_inference_claim), since a run whose completion came first may still be returning
    //    from its call. The cipher is laid down from the model's ONNX bytes alone.
    if (_inference_claims.load() == 0) (void)take_inference();   // the taken inference ends at once
    release_trainer();   // a trainer never called (no model, no tissue) goes too
    using namespace Iris::File::Serialization;
    // 3. The structure after the tiles, as IFE lays it out: the tile offsets, the layer extents, the cipher and the
    //    tile table that points at all three.
    std::vector<LayerExtentEntry> extents;
    for (const auto& layer : ife_extent().layers)
        extents.push_back({.X_TILES = layer.xTiles, .Y_TILES = layer.yTiles, .SCALE = layer.scale, .Z_PLANES = z_planes()});
    const Offset offsets_at = _builder->append(TileOffsetsCreateInfo{.entries = _builder.tile_offsets()});
    const Offset extents_at = _builder->append(LayerExtentsCreateInfo{.entries = extents});
    const Offset cipher_at  = lay_down_cipher();
    const Offset table_at   = _builder->append(TileTableCreateInfo{
        .ENCODING             = static_cast<Iris::File::constants::TileEncodings>(_desc.encoding),
        .FORMAT               = static_cast<Iris::File::constants::PixelFormats>(Iris::FORMAT_R8G8B8A8),
        .CIPHER_OFFSET        = cipher_at,
        .TILE_OFFSETS_OFFSET  = offsets_at,
        .LAYER_EXTENTS_OFFSET = extents_at,
        .X_EXTENT             = static_cast<std::uint32_t>(_layers.front().size.width),    // RTM Encode_17
        .Y_EXTENT             = static_cast<std::uint32_t>(_layers.front().size.height),
        .TILE_LENGTH          = RECUT_TILE});
    // 4. The metadata: its block claimed, then the blocks it points at, the source's ICC profile and measurements
    //    (D2) and the caller's attributes (D10), then the block filled; no associated images.
    const auto& measured = _source->measurements();
    const Offset metadata_at = _builder->claim(METADATA::header_size);
    const Offset icc_at = measured.icc_profile.empty() ? NULL_OFFSET :
        _builder->append(IccProfileCreateInfo{.bytes = reinterpret_cast<const BYTE*>(measured.icc_profile.data()),
                                              .count = measured.icc_profile.size()});
    const Offset attributes_at = append_attributes();
    const Version codec = get_codec_version();
    const float to_lowest = float(1u << (_layers.size() - 1));   // the lowest layer's downsample
    _builder->fill(metadata_at, MetadataCreateInfo{
        .CODEC_MAJOR       = static_cast<std::uint16_t>(codec.major),
        .CODEC_MINOR       = static_cast<std::uint16_t>(codec.minor),
        .CODEC_BUILD       = static_cast<std::uint16_t>(codec.build),
        .ATTRIBUTES_OFFSET = attributes_at,
        .ICC_COLOR_OFFSET  = icc_at,
        // IFE normalizes both to layer scale 1, the lowest resolution.
        .MICRONS_PIXEL     = float(measured.microns_per_pixel) * to_lowest,
        .MAGNIFICATION     = float(measured.magnification) / to_lowest,
        .MICRONS_PLANE     = float(measured.microns_between_planes),   // RTM Encode_13; 0 for one plane
    });
    // 5. RTM Encode_27: IFE's Builder fills the file summary it reserved after the header, its cipher run
    //    the placement append_cipher returned (none for a slide without a cipher).
    _builder.finalize({.tileTable = table_at, .metadata = metadata_at, .cipher = _cipher_run});
    // 6. The file renamed into place once its mapping is released, the log written beside it, and the encode done.
    _builder = Iris::File::Builder();
    std::filesystem::rename(_partial_file, _slide_file);
    write_log();
    _phase.store(Phase::DONE);
}

// RTM Identity_07: the caller's I2S pairs are the slide's one attributes block (D10).
Iris::File::Offset Encoder_t::append_attributes ()
{
    using namespace Iris::File::Serialization;
    if (_desc.attributes.empty()) return NULL_OFFSET;
    std::vector<AttributeSizeEntry> pairs;
    pairs.reserve(_desc.attributes.size());
    for (const auto& [key, value] : _desc.attributes)
        pairs.push_back({.key = key, .value = std::string(reinterpret_cast<const char*>(value.data()), value.size())});
    // Sorted by key so a slide hashes the same on every platform (D40): Attributes is a hash map,
    // whose iteration order each standard library sets its own way. The order means nothing to a
    // reader, which looks pairs up by key.
    std::ranges::sort(pairs, {}, &AttributeSizeEntry::key);
    const Offset sizes_at = _builder->append(AttributeSizesCreateInfo{.entries = pairs});
    const Offset bytes_at = _builder->append(AttributeBytesCreateInfo{.entries = pairs});
    return _builder->append(AttributesCreateInfo{
        .FORMAT       = static_cast<Iris::File::constants::MetadataFormats>(_desc.attributes.type),
        .VERSION      = _desc.attributes.version,
        .SIZES_OFFSET = sizes_at,
        .BYTES_OFFSET = bytes_at});
}

namespace {
/// @p value with @p digits decimals, or `inf`.
std::string decimals (double value, int digits)
{
    if (std::isinf(value)) return "inf";
    std::array<char, 64> text {};
    const int written = std::snprintf(text.data(), text.size(), "%.*f", digits, value);
    return std::string(text.data(), static_cast<std::size_t>(std::max(written, 0)));
}
constexpr int DB_DIGITS = 4, SSIM_DIGITS = 6, BITS_DIGITS = 6, SECONDS_DIGITS = 2;
} // namespace

/// The log's name for what trained the slide's model: none when the slide carries none.
std::string Encoder_t::trainer_name () const
{
    if (_model.onnx.empty()) return "none";
    switch (_cipher.model) {
        case EncoderModel::MODEL_NONE:      return "none";
        case EncoderModel::MODEL_REFERENCE: return _model_ran->device_trained ? "device" : "cpu";   // what ran, not what was built
        case EncoderModel::MODEL_CALLER:    return "caller";
    }
    return "none";   // unreachable: check_cipher refuses a value the enumeration does not hold
}

// RTM Encode_29 (DeviceInference_45.27)
/// The log's name for what ran the slide's model: the parent build's device or ONNX Runtime for the reference model, the
/// caller's own inference, or none when the model came without one.
std::string Encoder_t::inference_name () const
{
    if (!_has_inference) return "none";
    if (_cipher.model == EncoderModel::MODEL_CALLER) return "caller";
    return _model_ran->device_inference ? "device" : "onnx_runtime";   // what ran, not what was built
}

// RTM Encode_25: `key = value` lines beside the slide, `<source stem>.<encoding>.log`, written to a
// partial file and renamed into place, so no reader sees half a log. The finest layer's PSNR, and its SSIM when asked for,
// against the source as decoded, with the model and as drawn with the codebook; `final_*` repeats
// the last of these the slide carries.
void Encoder_t::write_log () const
{
    // 1. The finest tiles' scores summed in tile order, so the log is the same for any worker count, and the coded
    //    indices' bytes, each tile's lanes as written in its CIPHER block.
    Fidelity::Score decoded, model, drawn, tissue_decoded, tissue_model, tissue_drawn;
    std::uint64_t index_bytes = 0;
    for (const TileScores& tile : _finest_scores) {
        Fidelity::add(decoded, tile.decoded);
        Fidelity::add(model, tile.model);
        Fidelity::add(drawn, tile.drawn);
        Fidelity::add(tissue_decoded, tile.tissue_decoded);
        Fidelity::add(tissue_model, tile.tissue_model);
        Fidelity::add(tissue_drawn, tile.tissue_drawn);
    }

    for (const CodedTile& tile : _coded_tiles)
        for (const auto& lane : tile.lanes) index_bytes += lane.size();
    const bool has_scored_model = model.values != 0, has_codebook = drawn.values != 0;
    const Fidelity::Score* final_score = &decoded;   // the last stage the slide carries
    if (has_scored_model) final_score = &model;
    if (has_codebook) final_score = &drawn;
    // 2. The lines, in the order the log lists them.
    std::vector<std::pair<std::string, std::string>> lines {
        {"slide", _slide_file.filename().string()},
        {"encoding", std::string(encoding_word(_desc.encoding))},
        {"quality", std::to_string(_desc.quality)},
        {"tier", tier_name(_tier)},
        {"trainer", trainer_name()},
        {"finest_tiles", std::to_string(_finest_scores.size())},
    };
    if (!_tier_fallback.empty()) lines.emplace_back("tier_fallback", _tier_fallback);   // only where a faster tier was passed over
#if IRIS_SLIDE_VIDEO_EXT
    if (_video && _frames && _video->decodes_frames()) {   // RTM Decode_17: the source frames the vulkan tier's device decoded
        lines.emplace_back("frames_on_device", std::to_string(_frames_on_device.load()));
        lines.emplace_back("tiles_read_on_device", std::to_string(_tiles_read_on_device.load()));
        if (!_frame_decode_fallback.empty()) lines.emplace_back("frame_decode_fallback", _frame_decode_fallback);
    }
#endif
    if (!_model_ran->fallback.empty()) lines.emplace_back("model_fallback", _model_ran->fallback);   // only where the device was not used
    if (!_model.onnx.empty()) {
        lines.emplace_back("training_seconds", decimals(_training_seconds, SECONDS_DIGITS));
        lines.emplace_back("inference", inference_name());
        if (!_model_ran->inference_provider.empty()) lines.emplace_back("inference_provider", _model_ran->inference_provider);   // RTM Encode_44
        // The reference model's precision (D41); a caller's model brings its own, which the log does not know.
        if (_cipher.model == EncoderModel::MODEL_REFERENCE)
            lines.emplace_back("model_precision", std::string(precision_name(*_cipher.precision)));
    }
    if (_codebook) {
        const double cells = double(_finest_scores.size()) * Model::cells_of(RECUT_TILE);
        lines.emplace_back("codebook_entries", std::to_string(_codebook->fitted.entries));
        lines.emplace_back("codebook_bits_per_cell", decimals(8.0 * double(index_bytes) / cells, BITS_DIGITS));
    }
    lines.emplace_back("decoded_psnr_db", decimals(Fidelity::psnr(decoded), DB_DIGITS));
    if (_cipher.log_ssim) lines.emplace_back("decoded_ssim", decimals(Fidelity::ssim(decoded), SSIM_DIGITS));
    if (has_scored_model) {
        lines.emplace_back("network_psnr_db", decimals(Fidelity::psnr(model), DB_DIGITS));
        if (_cipher.log_ssim) lines.emplace_back("network_ssim", decimals(Fidelity::ssim(model), SSIM_DIGITS));
    }
    if (has_codebook) {
        lines.emplace_back("codebook_psnr_db", decimals(Fidelity::psnr(drawn), DB_DIGITS));
        if (_cipher.log_ssim) lines.emplace_back("codebook_ssim", decimals(Fidelity::ssim(drawn), SSIM_DIGITS));
    }
    // TissueWeighted_47.7 (decided 2026-12-13): each stage's PSNR weighted by each value's tissue weight, its opacity as the
    // viewer draws the slide, so white glass counts for nothing; the fidelity reported. The share is the slide's mean opacity.
    lines.emplace_back("tissue_share", decimals(decoded.values ? double(tissue_decoded.values) / (double(Model::TISSUE_WEIGHT_MAX) * double(decoded.values)) : 0.0, BITS_DIGITS));
    lines.emplace_back("decoded_tissue_psnr_db", decimals(Fidelity::psnr(tissue_decoded), DB_DIGITS));
    if (has_scored_model) lines.emplace_back("network_tissue_psnr_db", decimals(Fidelity::psnr(tissue_model), DB_DIGITS));
    if (has_codebook) lines.emplace_back("codebook_tissue_psnr_db", decimals(Fidelity::psnr(tissue_drawn), DB_DIGITS));
    lines.emplace_back("final_psnr_db", decimals(Fidelity::psnr(*final_score), DB_DIGITS));
    if (_cipher.log_ssim) lines.emplace_back("final_ssim", decimals(Fidelity::ssim(*final_score), SSIM_DIGITS));
    lines.emplace_back("slide_bytes", std::to_string(std::filesystem::file_size(_slide_file)));
    lines.emplace_back("encode_seconds",
                       decimals(std::chrono::duration<double>(std::chrono::steady_clock::now() - _encode_started).count(), SECONDS_DIGITS));
    // 3. Written to a hidden partial file beside the slide, then renamed into place.
    std::filesystem::path log = _slide_file;
    log.replace_extension(".log");
    const std::filesystem::path partial = log.parent_path() / ("." + log.filename().string() + ".partial");
    {
        std::ofstream out(partial, std::ios::binary | std::ios::trunc);
        for (const auto& [key, value] : lines) out << key << " = " << value << '\n';
        if (!out.flush()) throw std::runtime_error("the encode's log was not written to " + partial.string());
    }
    std::filesystem::rename(partial, log);
}

void Encoder_t::fail (const std::string& why) noexcept
{
    // 1. The first failure is the one reported, cut to the fixed message buffer.
    const bool is_reported = _failure_claimed.test_and_set();
    if (is_reported) return;
    const std::size_t kept_bytes = std::min(why.size(), _failure_message.size() - 1);
    std::memcpy(_failure_message.data(), why.data(), kept_bytes);
    _failure_message[kept_bytes] = '\0';
    // 2. An ACTIVE or SEALING encode becomes FAILED, and lets go of what the caller handed it.
    for (Phase from : {Phase::ACTIVE, Phase::SEALING}) {
        const bool is_failed = _phase.compare_exchange_strong(from, Phase::FAILED);
        if (!is_failed) continue;
        // RTM Encode_22: no task calling the caller's inference: it goes now; else the last to return lets it go.
        if (_inference_claims.load() == 0) (void)take_inference();   // the taken inference ends at once
        release_trainer();
        return;
    }
}

void Encoder_t::charge (std::int64_t bytes) noexcept
{
    const std::int64_t resident_now = _resident_bytes.fetch_add(bytes) + bytes;
    for (std::int64_t peak = _peak_resident_bytes.load(); resident_now > peak;) {   // a failed exchange reloads peak
        const bool is_raised = _peak_resident_bytes.compare_exchange_weak(peak, resident_now);
        if (is_raised) return;
    }
}

EncoderProgress Encoder_t::snapshot () const
{
    const Phase phase = _phase.load();
    return {.state               = public_state(phase),
            .fraction            = float(_tiles_written.load()) / float(_tiles_total),
            .file                = _slide_file,
            .error               = phase == Phase::FAILED ? std::string(_failure_message.data()) : std::string(),
            .resident_bytes      = std::uint64_t(std::max<std::int64_t>(0, _resident_bytes.load())),
            .peak_resident_bytes = std::uint64_t(std::max<std::int64_t>(0, _peak_resident_bytes.load())),
            .memory_budget       = _budget};
}

void Encoder_t::interrupt ()
{
    auto active = Phase::ACTIVE;
    const bool is_interrupted = _phase.compare_exchange_strong(active, Phase::INTERRUPTED);
    if (!is_interrupted)
        throw std::runtime_error(std::string("only an active encode is interrupted; this one is ") + phase_name(active) +
                                 (active == Phase::SEALING ? ", writing its file's structure, and completes" : ""));
    _pool->terminate();
    // RTM Encode_22: no task calling the caller's inference: it goes now; else the last to return lets it go.
    if (_inference_claims.load() == 0) (void)take_inference();   // the taken inference ends at once
    release_trainer();
}

// MARK: - The boundary

namespace {
/// Runs a boundary's @p body, translating any exception into a Result naming @p call, so no
/// exception crosses the boundary and every boundary reports alike.
Result at_boundary (const char* call, std::invocable auto&& body) noexcept
{
    try {
        body();
        return Result::success();
    } catch (const std::exception& error) {
        return codec_failure(SlideError::ENCODER_FAILED, error.what());
    } catch (...) {
        return codec_failure(SlideError::ENCODER_FAILED, std::string(call) + " failed with an unknown exception");
    }
}

// RTM Encode_35
/// The tier @p desc asks for, refused by name where the build does not carry it or the encoding cannot take it: a parent
/// build's device makes one-plane AV1 tiles alone.
void check_tier (const EncoderDesc& desc)
{
    if (desc.tier == EncodeTier::FIRST_THAT_STARTS || desc.tier == EncodeTier::CPU) return;
    const std::string asked = std::string("the ") + tier_name(desc.tier) + " tier";
#if !IRIS_CORE_DEVICE_ACTIVE
    if (desc.tier == EncodeTier::PARENT) throw std::runtime_error(asked + " is refused: this build carries no parent build's device");
#endif
#if !IRIS_SLIDE_VIDEO_EXT
    if (desc.tier == EncodeTier::VULKAN) throw std::runtime_error(asked + " is refused: this build carries no Vulkan video tier");
#endif
    if (desc.encoding != TILE_ENCODING_AV1)
        throw std::runtime_error(asked + " is refused for " + tile_encoding_name(desc.encoding) + " tiles: it makes AV1 tiles alone");
}

/// Every check the descriptor alone decides, made before a source is opened so a wrong option is
/// refused by name without reading the slide; throws naming the value refused.
void check_desc (const EncoderDesc& desc)
{
    check_attributes(desc.attributes);   // D10
    if (reductions_per_step(desc.layer_step) == 0)
        throw std::runtime_error("layer step " + std::to_string(desc.layer_step) + " is not a power of two from 2");
    if (!is_written_encoding(desc.encoding))
        throw std::runtime_error("the encoder does not write " + tile_encoding_name(desc.encoding));
    if (desc.quality < QUALITY_MIN || desc.quality > QUALITY_MAX)
        throw std::runtime_error("quality " + std::to_string(desc.quality) + " is outside 1-100");
    // RTM Encode_16: effort is AV1's speed setting (D25); the JPEG path sets nothing an effort could
    // change today (libjpeg-turbo's optimized Huffman tables are not set), so it takes EFFORT_MIN alone.
    if (desc.effort > EFFORT_MAX)
        throw std::runtime_error("effort " + std::to_string(int(desc.effort)) + " is outside " + std::to_string(int(EFFORT_MIN)) +
                                 "-" + std::to_string(int(EFFORT_MAX)));
    if (desc.effort != EFFORT_MIN && desc.encoding != TILE_ENCODING_AV1)
        throw std::runtime_error("effort " + std::to_string(int(desc.effort)) + " is refused for " + tile_encoding_name(desc.encoding) +
                                 ", whose encode sets nothing an effort changes today; only AV1 tiles take an effort above " + std::to_string(int(EFFORT_MIN)));
    // RTM Encode_13: AV1 tiles are 4:2:0 alone (D22), so another chroma is refused before it could
    // be written as something else.
    if (!desc.subsampling) throw std::runtime_error("the descriptor reached its checks with no subsampling (with_encoder_defaults fills it)");
    if (desc.encoding == TILE_ENCODING_AV1 && *desc.subsampling != SUBSAMPLE_420)
        throw std::runtime_error("AV1 tiles are 4:2:0 (subsampling 420); subsampling " +
                                 std::string(subsampling_name(*desc.subsampling)) + " is refused");
    if (desc.concurrency == 0) throw std::runtime_error("concurrency 0 is refused: an encode needs at least 1 worker thread");
    if (!std::filesystem::is_directory(desc.destination))
        throw std::runtime_error("the destination " + desc.destination.string() + " is not a folder");
    check_tier(desc);
}

/// The encoder for @p source, after the descriptor's checks and the source's; throws naming the value refused.
Encoder make_encoder (const EncoderDesc& given, const EncoderCipher& cipher, std::unique_ptr<Source> source, PressureProbe probe)
{
    // 1. The encoder's own value in each field the caller left unset (RTM Encode_30), then the descriptor, the cipher
    //    and the source refused by name before anything is made.
    const EncoderDesc desc = with_encoder_defaults(given);
    if (!source) throw std::runtime_error("create_encoder was given no source");
    check_desc(desc);
    check_cipher(cipher);   // RTM Encode_22
    // RTM Encode_13: AV1 alone carries a Z-stack (D9); IFE's plane count is 16-bit.
    const std::uint32_t planes = source->planes();
    if (planes == 0 || planes > std::numeric_limits<std::uint16_t>::max())
        throw std::runtime_error("the source has " + std::to_string(planes) + " focal planes; 1 to 65535 are encoded");
    if (planes > 1 && desc.encoding != TILE_ENCODING_AV1)
        throw std::runtime_error("the source has " + std::to_string(planes) + " focal planes and " + tile_encoding_name(desc.encoding) +
                                 " tiles carry one; a Z-stack is encoded as TILE_ENCODING_AV1 (JPEG holds a single plane)");
    // RTM Encode_35: a device's tier makes one plane's tiles from a source stored as frames.
    if (desc.tier == EncodeTier::PARENT || desc.tier == EncodeTier::VULKAN) {
        const std::string asked = std::string("the ") + tier_name(desc.tier) + " tier";
        if (planes > 1) throw std::runtime_error(asked + " is refused for a Z-stack of " + std::to_string(planes) + " focal planes: it makes one plane's tiles");
        if (!source->frame_grid()) throw std::runtime_error(asked + " is refused: the source is not stored as frames");
    }
    if (source->size().width == 0 || source->size().height == 0)
        throw std::runtime_error("the source is " + std::to_string(source->size().width) + " x " +
                                 std::to_string(source->size().height) + " pixels; an empty slide is not encoded");
    // 2. The memory budget: the caller's, or half of physical memory (D26).
    const std::uint64_t budget = desc.memory_budget ? desc.memory_budget : physical_memory() / BUDGET_DIVISOR;
    // 3. RTM Encode_22: an encoder whose last handle drops inside one of its own tasks (a caller's callback
    //    let go that held the handle) ends on a thread of its own: its destructor joins the pool, the
    //    worker that dropped it among them, before any member goes, and the pool's destructor must not
    //    run on one of its own workers. The thread's callable owns the encoder and is destroyed on that
    //    thread; a thread that cannot start terminates the process (noexcept), since the encoder can be
    //    destroyed nowhere else. The thread is detached because nothing outlives the encoder to join it:
    //    a process that exits while it runs ends the destruction there, the operating system releasing
    //    the pool's threads and the partial file's mapping, and the encode's hidden `.partial` file stays
    //    in the destination, as after a crash, until the next encode of that source removes it first.
    const auto delete_encoder = [](Encoder_t* encoder) noexcept {
        std::unique_ptr<Encoder_t> owned(encoder);
        if (t_encoder_of_task != encoder) return;   // owned ends the encoder here
        std::thread([ended = std::move(owned)]() noexcept {}).detach();
    };
    // 4. The encoder itself, which refuses a budget below the least this slide needs at once.
    auto made = std::make_unique<Encoder_t>(desc, cipher, std::move(source), budget, probe);
    return Encoder(made.release(), delete_encoder);   // shared_ptr calls delete_encoder if it cannot allocate its count
}

/// The encoder a boundary was handed, or a throw naming @p call when it was given none.
Encoder_t& encoder_of (const Encoder& encoder, const char* call)
{
    if (!encoder) throw std::runtime_error(std::string(call) + " was given no encoder");
    return *encoder;
}
} // namespace

Result encoder_output_name (const std::filesystem::path& source, Encoding encoding, std::string& name) noexcept
{
    return at_boundary("encoder_output_name", [&name, &source, encoding] { name = output_file_name(source, encoding); });
}

Result create_encoder (const EncoderDesc& desc, Encoder& encoder) noexcept
{
    return create_encoder(desc, EncoderCipher {}, encoder);   // the reference model's cipher (D33)
}

// RTM Encode_22
Result create_encoder (const EncoderDesc& desc, const EncoderCipher& cipher, Encoder& encoder) noexcept
{
    return at_boundary("create_encoder", [&desc, &cipher, &encoder] {
        check_desc(with_encoder_defaults(desc));       // refused before the source is opened
        check_cipher(cipher);
        encoder = make_encoder(desc, cipher, open_source(desc.source), memory_pressure);
    });
}

Result create_encoder (const EncoderDesc& desc, std::unique_ptr<Source> source, Encoder& encoder, PressureProbe probe) noexcept
{
    return create_encoder(desc, EncoderCipher {}, std::move(source), encoder, probe);
}

Result create_encoder (const EncoderDesc& desc, const EncoderCipher& cipher, std::unique_ptr<Source> source, Encoder& encoder, PressureProbe probe) noexcept
{
    return at_boundary("create_encoder", [&desc, &cipher, &source, &encoder, probe] {
        encoder = make_encoder(desc, cipher, std::move(source), probe);
    });
}

Result dispatch_encoder (const Encoder& encoder) noexcept
{
    return at_boundary("dispatch_encoder", [&encoder] { encoder_of(encoder, "dispatch_encoder").dispatch(); });
}

Result encoder_progress (const Encoder& encoder, EncoderProgress& progress) noexcept
{
    return at_boundary("encoder_progress", [&encoder, &progress] { progress = encoder_of(encoder, "encoder_progress").snapshot(); });
}

Result interrupt_encoder (const Encoder& encoder) noexcept
{
    return at_boundary("interrupt_encoder", [&encoder] { encoder_of(encoder, "interrupt_encoder").interrupt(); });
}
} // END IRIS SLIDE NAMESPACE
