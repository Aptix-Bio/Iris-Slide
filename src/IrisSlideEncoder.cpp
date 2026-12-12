//
//  IrisSlideEncoder.cpp
//  Iris
//
//  The encoder (ARCHITECTURE D14), rebuilt from scratch and cut over 2026-11-27.
//
//  The work is a fixed schedule of rows: every row of every layer, in the order a sequential
//  encode would make them, base rows read in order and each derived row as soon as the rows it
//  reads are made. A row's tiles are worked as tasks on the encoder's thread pool (Iris::Async):
//  each tile is a task that reads its source tile (a Source is read from any number of threads at
//  once), compresses it and stores it; a derived row's tiles are reduced and compressed per tile. The task that finishes a row's last
//  tile counts its row done and calls advance(), which starts what has become ready, writes
//  finished rows to IFE's Builder in schedule order, and releases what no row still reads.
//  advance() is claimed by one thread at a time with an atomic flag; a thread that finds it
//  claimed leaves a request and moves on, and the claimant runs again for it (claim and move on,
//  the style guide's Control flow), so nothing on the encode's path waits.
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
#include "IrisSlideEncoderOptions.hpp"
#include "IrisSlideAv1Decode.hpp"
#include "IrisSlideAv1Tiles.hpp"
#include "IrisSlideCipherAppend.hpp"
#include "IrisSlideEncoderFit.hpp"
#include "IrisSlideDeviceHooks.hpp"
#include "IrisSlideFidelity.hpp"
#include "IrisSlideModel.hpp"
#if IRIS_SLIDE_ONNX_RUNTIME
#include "IrisSlideModelValidation.hpp"
#include "IrisSlideOnnx.hpp"
#endif

namespace IrisSlide {
namespace {
/// The default budget is this fraction of physical memory: a half (D26, amending Q20's quarter, 2026-11-27).
constexpr std::uint64_t BUDGET_DIVISOR = 2;
/// A derived row reads up to 4 rows of the layer below; with the row being made, 5 rows of each
/// layer is the smallest working set an encode can progress in.
constexpr std::uint64_t ROWS_HELD = 5;

/// The machine's physical memory; throws naming the system call that could not say, so the
/// default budget is never silently 0.
std::uint64_t physical_memory ()
{
#if defined(__APPLE__)
    std::uint64_t bytes = 0;
    std::size_t length = sizeof(bytes);
    const bool is_read = sysctlbyname("hw.memsize", &bytes, &length, nullptr, 0) == 0 && bytes > 0;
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
    const long pages = sysconf(_SC_PHYS_PAGES), page = sysconf(_SC_PAGE_SIZE);
    const bool is_read = pages > 0 && page > 0;
    if (!is_read) throw std::runtime_error("sysconf gave " + std::to_string(pages) + " pages of " + std::to_string(page) +
                                           " bytes; pass a memory budget");
    return std::uint64_t(pages) * std::uint64_t(page);
#endif
}

/// Whether this encoder writes @p encoding (a row of ENCODING_NAMES).
bool is_written_encoding (Encoding encoding) noexcept
{
    return std::any_of(ENCODING_NAMES.begin(), ENCODING_NAMES.end(),
                       [encoding](const EncodingName& row) { return row.encoding == encoding; });
}
/// <source stem>.<encoding word>.iris; throws naming an encoding this encoder does not write.
std::string file_name (const std::filesystem::path& source, Encoding encoding)
{
    if (!is_written_encoding(encoding))
        throw std::runtime_error("the encoder does not write " + tile_encoding_name(encoding));
    return source.stem().string() + "." + std::string(encoding_word(encoding)) + ".iris";
}

/// The encoder's one way out for pixels: a 256-pixel RGBA8 tile, its @p planes focal planes back
/// to back in Z order, compressed in the IFE tile encoding the file declares. An encoding is one
/// case here (JPEG: libjpeg-turbo through the codec context, one plane; AV1: libaom, every plane
/// in Z order, IrisSlideAv1Tiles.hpp).
Buffer compress_tile (const Context& context, Encoding encoding, const std::vector<std::uint8_t>& rgba,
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
            std::vector<std::span<const std::uint8_t>> ordered;
            for (std::uint32_t plane = 0; plane < planes; ++plane)
                ordered.push_back(std::span<const std::uint8_t>(rgba).subspan(plane * TILE_BYTES, TILE_BYTES));
            const std::vector<std::uint8_t> stream = encode_av1_tile(ordered, quality, effort);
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
    for (std::size_t at = 0; at < text.size();) {
        const auto lead = static_cast<std::uint8_t>(text[at]);
        const auto row  = std::find_if(UTF8_LEADS.begin(), UTF8_LEADS.end(),
                                       [lead](const Utf8Lead& r) { return lead >= r.first && lead <= r.last; });
        if (row == UTF8_LEADS.end() || text.size() - at < row->length) return at;
        for (std::size_t i = 1; i < row->length; ++i) {
            const auto byte = static_cast<std::uint8_t>(text[at + i]);
            const auto low  = i == 1 ? row->second_low  : UTF8_CONTINUATION_LOW;
            const auto high = i == 1 ? row->second_high : UTF8_CONTINUATION_HIGH;
            if (byte < low || byte > high) return at;
        }
        at += row->length;
    }
    return std::u8string_view::npos;
}
std::string format_name (MetadataType type)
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
        throw std::runtime_error("the encoder refused the caller's attributes declared " + format_name(attributes.type) +
                                 ": a caller's pairs are written only as METADATA_I2S");
    if (attributes.version == 0)
        throw std::runtime_error("the encoder refused the caller's METADATA_I2S attributes at version 0: "
                                 "an I2S claim names the I2S version its pairs conform to");
    std::uint64_t bytes = 0;
    for (const auto& [key, value] : attributes) {
        const auto wide = std::find_if(key.begin(), key.end(), [](char c) { return static_cast<unsigned char>(c) > ASCII_LAST; });
        if (wide != key.end())
            throw std::runtime_error("the encoder refused the attribute key \"" + key + "\": byte " +
                                     std::to_string(wide - key.begin()) + " is not ASCII");
        if (key.size() > std::numeric_limits<std::uint16_t>::max())
            throw std::runtime_error("the encoder refused the attribute key \"" + key + "\": " +
                                     std::to_string(key.size()) + " bytes, past the 16-bit KEY_SIZE");
        const auto invalid = first_invalid_utf8(value);
        if (invalid != std::u8string_view::npos)
            throw std::runtime_error("the encoder refused the value of attribute key \"" + key + "\": byte " +
                                     std::to_string(invalid) + " begins no UTF-8 sequence");
        bytes += key.size() + value.size();
    }
    if (bytes > std::numeric_limits<std::uint32_t>::max())
        throw std::runtime_error("the encoder refused the caller's attributes: " + std::to_string(bytes) +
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
///   for, its window of up to 4 x 4 (the 2 x 2 under it and the bicubic halo around them, rows_read). The worker
///   that makes the last of them generates the tile at once, inline, as part of its own task.
/// - `holders`: who still needs each tile's pixels, the tile itself until it is encoded and each tile above whose
///   window reads it. Whichever lets go last frees them, the moment nothing needs them.
/// Streams are kept until written in schedule order, so a slide is the same bytes every run (D24); a stream is small
/// beside the pixels it was made from.
struct Row {
    enum class Stage : std::uint8_t { WAITING, WORKING, DONE, WRITTEN };
    std::vector<std::vector<std::uint8_t>>  pixels;
    std::vector<Buffer>                     streams;
    std::vector<std::atomic<std::uint32_t>> sources_left;
    std::vector<std::atomic<std::uint32_t>> holders;
    std::atomic<std::uint32_t>              remaining {0};   // the row's tiles not yet made
    std::atomic<Stage>                      stage {Stage::WAITING};
};
/// A tile of the pyramid: its layer (0 the source's), row and column.
struct TilePlace {
    std::uint32_t depth;
    std::uint32_t row;
    std::uint32_t column;
};
struct Layer {
    LayerSize         size;
    bool              written = true;   // false for a 2x layer a larger layer step skips
    std::uint32_t     across = 0, down = 0;
    std::vector<Row>  rows;
};
struct Job {
    std::uint32_t depth;   // 0 is the source's own layer, the highest resolution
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

/// The rows of layer depth - 1 that row @p row of layer depth reads: its region spans source
/// rows 512·row - 3 to 512·row + 514, tile rows 2·row - 1 to 2·row + 2, clamped to the layer.
std::pair<std::uint32_t, std::uint32_t> rows_read (std::uint32_t row, std::uint32_t down_below) noexcept
{
    const std::uint32_t first = row == 0 ? 0 : 2 * row - 1;
    return {first, std::min(2 * row + 2, down_below - 1)};
}

/// RTM Encode_22: the encoder whose task this thread is running, or none. A task that lets go of a
/// caller's callback can drop the last handle to its own encoder, and an encoder must not end on its
/// own pool's thread, whose destructor joins that thread (the encoder's deleter, make_encoder).
thread_local const Encoder_t* t_task_of = nullptr;

/// t_task_of set for the scope of one task's body, and put back after it.
class TaskOf {
public:
    explicit TaskOf (const Encoder_t* encoder) noexcept : _before(t_task_of) { t_task_of = encoder; }
    ~TaskOf () { t_task_of = _before; }
    TaskOf (const TaskOf&) = delete;
    TaskOf& operator= (const TaskOf&) = delete;

private:
    const Encoder_t* _before;
};
} // namespace

// RTM Encode_09, Encode_10, Encode_11, Encode_12, Concurrency_04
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
    void advance () noexcept;
    void step ();
    /// The system's memory pressure, read again once MEMORY_PRESSURE_INTERVAL has passed (D26).
    void read_pressure () noexcept;
    bool is_base_row_admitted () const noexcept;
    /// Starts base row @p row: charges it and issues a task a tile (base_tile_task).
    void start_base_row (std::uint32_t row);
    /// A base tile's task: makes it, then every tile above that it, or a tile it made, completes (FreedOnReduce_45.29).
    void base_tile_task (std::uint32_t row, std::uint32_t x) noexcept;
    /// Makes @p tile: reads a base tile or reduces a derived one from its window, encodes it where its layer is
    /// written, lets go of what it no longer needs, and adds to @p ready each tile above it now complete. False when
    /// the encode stopped or the tile failed, which fails the encode.
    bool make_tile (const TilePlace& tile, std::vector<TilePlace>& ready) noexcept;
    /// One holder of @p tile's pixels lets go; the last frees them and uncharges them.
    void let_go_of_pixels (const TilePlace& tile) noexcept;
    /// Calls @p each with every tile of the layer below that derived @p tile's reduction reads: rows and columns
    /// 2i - 1 to 2i + 2 (rows_read), clamped to the layer.
    template <class Each>
    void for_each_source (const TilePlace& tile, Each&& each) const
    {
        const Layer& below = _layers[tile.depth - 1];
        const auto [first_row, last_row] = rows_read(tile.row, below.down);
        const auto [first_column, last_column] = rows_read(tile.column, below.across);
        for (std::uint32_t r = first_row; r <= last_row; ++r)
            for (std::uint32_t c = first_column; c <= last_column; ++c) each(TilePlace {tile.depth - 1, r, c});
    }
    /// Calls @p each with every tile of the layer above whose reduction reads @p tile: those whose window
    /// (for_each_source) holds it, within one of half its row and column; each checked against rows_read itself.
    template <class Each>
    void for_each_reader (const TilePlace& tile, Each&& each) const
    {
        const Layer& here = _layers[tile.depth];
        const Layer& above = _layers[tile.depth + 1];
        const auto readers_of = [](std::uint32_t index, std::uint32_t count_here, std::uint32_t count_above, auto&& on_reader) {
            const std::uint32_t first = index / 2 >= 1 ? index / 2 - 1 : 0, last = std::min(index / 2 + 1, count_above - 1);
            for (std::uint32_t reader = first; reader <= last; ++reader) {
                const auto [reads_from, reads_to] = rows_read(reader, count_here);
                if (index >= reads_from && index <= reads_to) on_reader(reader);
            }
        };
        readers_of(tile.row, here.down, above.down, [&](std::uint32_t reader_row) {
            readers_of(tile.column, here.across, above.across, [&](std::uint32_t reader_column) {
                each(TilePlace {tile.depth + 1, reader_row, reader_column});
            });
        });
    }
    void tile_done (std::uint32_t depth, std::uint32_t row) noexcept;
    void write (const Job& job);
    void finish ();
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
    void fail (const std::string& why) noexcept;
    void charge (std::int64_t bytes) noexcept;
    /// What a row of layer @p depth charges when it starts: its tiles' pixels and, for a written
    /// layer, room for each tile's compressed stream, settled to the stream's size once it is made,
    /// so a stream waiting its turn to be written is inside the budget (ZStackBudget_27.10). A
    /// compressed tile is taken to be no larger than its pixels, which the Builder's capacity assumes too.
    std::uint64_t row_charge (std::uint32_t depth) const noexcept
    {
        const std::uint64_t allowance = _layers[depth].written ? _tile_bytes : 0;
        return std::uint64_t{_layers[depth].across} * (_tile_bytes + allowance);
    }
    void issue (std::invocable auto&& body);
    // RTM Encode_21, Encode_22, Encode_23: the cipher's stages, before the main encode (D34).
    void fit_samples ();
    void choose_samples () noexcept;
    void prepare_sample (std::size_t at) noexcept;
    void train_model () noexcept;
    void model_trained (const Result& result, TrainedModel&& model) noexcept;   // takes `model` when the encode is active
    void fit_codebook () noexcept;
    void score_tile (std::uint32_t x, std::uint32_t r, std::span<const std::uint8_t> pixels, const Buffer& stream);
    /// Each tile of @p images against the tile of @p sources at the same place, its SSIM added to the score @p into
    /// names for it, when the encode asks for SSIM (ScoreOnce_45.5); nothing otherwise.
    void add_ssim (std::span<const std::uint8_t> images, std::span<const std::uint8_t> sources,
                   std::span<Fidelity::Score* const> into) const;
    // RTM Encode_29 (InferenceHookBatched_45.3): the model's inference handed batches of tiles, the
    // training samples' and then the finest layer's, each run on from its completion: nothing waits.
    struct InferenceRun;
    void infer_samples () noexcept;
    void issue_run (const std::shared_ptr<InferenceRun>& run) noexcept;
    [[nodiscard]] ModelInference run_inferred (const std::shared_ptr<InferenceRun>& run, Result result) noexcept;
    void run_finished (const std::shared_ptr<InferenceRun>& run, const Result& result) noexcept;
    void finish_tile (const std::shared_ptr<InferenceRun>& run, std::uint32_t tile) noexcept;
    [[nodiscard]] ModelInference run_let_go (InferenceRun& run) noexcept;
    // RTM Encode_22, Encode_29: a run's claim on the caller's inference (_model.correct) from its call until
    // its completion, so the encoder lets the inference go once the encode has stopped and no run holds it.
    bool claim_inference () noexcept;
    // A claim returned, and the inference taken once no claim is held and the encode is done inferring:
    // each hands back what it lets go of, which the caller drops where it may (outside the guard's lock).
    [[nodiscard]] ModelInference returned_inference () noexcept;
    [[nodiscard]] ModelInference taken_inference () noexcept;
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

    EncoderDesc                  _desc;
    EncoderCipher                _cipher;        // the slide's model and codebook (RTM Encode_22)
    std::filesystem::path        _file, _scratch;
    std::unique_ptr<Source>      _source;
    Context                      _context;
    std::uint32_t                _planes;        // every tile's focal planes (RTM Encode_13)
    std::uint64_t                _tile_bytes;    // a tile's pixels: _planes × TILE_BYTES
    std::vector<Layer>           _layers;
    std::vector<Job>             _schedule;
    // advance()'s cursors, under its claim: base rows started in row order, derived rows started
    // and every row written in schedule order.
    std::uint32_t                _next_base = 0;
    std::size_t                  _next_write = 0;
    std::uint32_t                _rows_in_flight = 0;   // base rows started and not yet written
    std::uint64_t                _tiles_total = 0;
    std::atomic<std::uint64_t>   _tiles_written {0};
    std::uint64_t                _budget;
    std::uint64_t                _smallest = 0;   // the least this slide can keep to; the floor under pressure
    std::uint64_t                _working_set = 0;   // what base rows are admitted against: the least, and rows to keep every worker busy
    PressureProbe                _probe;
    // advance()'s, under its claim: the last pressure read and when.
    MemoryPressure               _pressure = MemoryPressure::NORMAL;
    std::chrono::steady_clock::time_point _pressure_read {};
    std::uint64_t                _reserve = 0;   // kept free for derived rows and every worker's scratch
    std::atomic<std::int64_t>    _resident {0};
    std::atomic<std::int64_t>    _peak {0};
    std::atomic<bool>            _advancing {false};
    std::atomic<std::uint32_t>   _advance_requests {0};
    std::atomic<Phase>           _phase {Phase::READY};
    std::atomic_flag             _failure_claimed = ATOMIC_FLAG_INIT;
    std::array<char, ERROR_CAPACITY> _error {};
    Iris::File::Builder          _builder;
    // The cipher (EncoderTakesNetwork_32.5): the candidates scored, the samples kept, the model as its
    // trainer handed it back, the codebook fitted to it and each finest-layer tile's coded indices.
    struct Candidate { std::uint32_t x = 0, y = 0; double score = 0.0; };
    std::vector<Candidate>       _candidates;
    std::atomic<std::uint32_t>   _fit_remaining {0};
    std::vector<std::uint32_t>   _chosen;           // indices into _candidates, best first
    std::vector<std::vector<std::uint8_t>> _sample_decoded, _sample_source;   // RGB8, one a chosen tile
    std::vector<ModelSample>   _train_samples, _held_samples;
    TrainedModel                 _model;
    // RTM Encode_29: a batch handed to the model's inference (_model.correct): its tiles, whose spans the
    // inference reads and writes until it completes; the claim on the inference it holds, returned once
    // both the call has returned and its completion has been called (`holders`), so a completion called
    // inside the call never lets go of the inference that is running; the bytes it holds against the budget.
    struct InferenceRun {
        bool                       samples = false;   // the training samples, or the finest layer's tiles
        std::size_t                first = 0;         // the first sample's or finest tile's index
        std::uint32_t              tiles = 0;
        std::vector<std::uint8_t>  decoded;           // tiles x RGB8, one after another
        std::vector<float>         corrections;       // one a value of `decoded`
        std::int64_t               charged = 0;
        std::atomic_flag           completed = ATOMIC_FLAG_INIT;   // the completion called, or the call threw first
        std::atomic<std::uint32_t> holders {2};       // the call and the completion
        std::atomic<std::uint32_t> unfinished {0};    // the run's finest tiles not yet scored
    };
    bool                         _infers = false;    // the model came with its inference: set before any tile is read
    std::uint32_t                _batch_tiles = 1;   // _model.batch_tiles, checked
    // Each finest tile's decoded and source RGB8 from its score until its run is made and it is scored, each
    // written by the tile's own worker alone; and each group of _batch_tiles tiles' count of tiles to come,
    // the tile that ends it making the group's run (claim and move on, so the batches are the same for any
    // worker count).
    std::vector<std::vector<std::uint8_t>> _tile_decoded, _tile_source;
    std::unique_ptr<std::atomic<std::uint32_t>[]> _group_remaining;
    std::atomic<std::uint64_t>   _scoring {0};       // finest tiles handed on to the inference and not yet scored
    std::vector<std::vector<float>> _sample_corrections;   // the training samples' then the held-out samples', charged while held
    std::int64_t                 _sample_charge = 0;
    std::atomic<std::uint32_t>   _sample_runs {0};   // the samples' runs not yet finished
    // RTM Encode_22: the tasks holding a claim on _model.correct, and whether it was let go
    // (claim_inference, returned_inference, taken_inference).
    std::atomic<std::uint32_t>   _inference_users {0};
    std::atomic_flag             _inference_released = ATOMIC_FLAG_INIT;
    std::atomic_flag             _trainer_taken = ATOMIC_FLAG_INIT;   // take_trainer
    std::optional<CipherCodebook> _codebook;
    std::vector<CodedTile>       _coded;            // one a finest-layer tile, row-major
    Iris::File::CipherRunPlacement _cipher_run {};   // where append_cipher laid the cipher down; empty without one (RTM Encode_27)
    // The encode's scores for its log (EncoderQualityLog_32.15): each finest-layer tile's shown plane as
    // decoded, with the model and as drawn with the codebook, written by the tile's own worker and
    // summed in tile order once the slide is sealed, so the log is the same for any worker count; the
    // held-out samples' before and after training; when the encode and the training started, and how
    // long the training took.
    struct TileScores { Fidelity::Score decoded, model, drawn; };
    std::vector<TileScores>      _scores;
    Fidelity::Score               _held_decoded, _held_model;
#if IRIS_SLIDE_ONNX_RUNTIME
    std::unique_ptr<const OnnxSsim> _ssim;   // the log's SSIM, made when the encode asks for it (ScoreOnce_45.5)
#endif
    std::chrono::steady_clock::time_point _started {}, _training_started {};
    double                       _training_seconds = 0.0;
    /// What a trainer's completion reaches: this encoder while it lives, and whether the completion
    /// has been called, so a late call or a second one does nothing.
    struct TrainedGuard {
        std::mutex       mutex;
        Encoder_t*       encoder = nullptr;
        std::atomic_flag called  = ATOMIC_FLAG_INIT;
    };
    std::shared_ptr<TrainedGuard> _guard = std::make_shared<TrainedGuard>();
    // Declared last, destroyed first: the pool's destructor runs its pending tasks, so nothing
    // above is destroyed while a task can still reach it.
    std::unique_ptr<Iris::Async::Pool> _pool;
};

Encoder_t::Encoder_t (const EncoderDesc& desc, const EncoderCipher& cipher, std::unique_ptr<Source> source, std::uint64_t budget, PressureProbe probe) :
_desc       (desc),
_cipher     (cipher),
_file       (desc.destination / file_name(desc.source, desc.encoding)),
_scratch    (desc.destination / ("." + file_name(desc.source, desc.encoding) + ".partial")),
_source     (std::move(source)),
_context    (create_context(ContextCreateInfo {})),
_planes     (_source->planes()),
_tile_bytes (std::uint64_t{TILE_BYTES} * _planes),
_budget     (budget),
_probe      (probe),
_pool       (std::make_unique<Iris::Async::Pool>(desc.concurrency))
{
    // RTM Encode_20: a precision left unset is the slide's default, now that its focal planes are known.
    if (!_cipher.precision) _cipher.precision = default_precision(_planes);
#if IRIS_SLIDE_ONNX_RUNTIME
    // RTM Encode_25 (ScoreOnce_45.5): SSIM's graph loaded once, when the encode asks for SSIM; check_cipher refused
    // the option in a build without ONNX Runtime.
    if (_cipher.log_ssim) _ssim = std::make_unique<const OnnxSsim>(RECUT_TILE);
#endif
    // The layers, the source's first, each the 2x reduction of the one before, every
    // log2(step)-th written, until a written one fits one tile.
    const std::uint32_t per_step = reductions_per_step(desc.layer_step);
    for (LayerSize size = _source->size();; size = reduced(size)) {
        const auto depth = static_cast<std::uint32_t>(_layers.size());
        Layer& layer = _layers.emplace_back();
        layer.size    = size;
        layer.written = depth % per_step == 0;
        layer.across = tiles_across(size);
        layer.down   = tiles_down(size);
        layer.rows   = std::vector<Row>(layer.down);
        for (auto& row : layer.rows) {
            row.pixels.resize(layer.across);
            row.streams.resize(layer.across);
            row.holders = std::vector<std::atomic<std::uint32_t>>(layer.across);
            for (auto& holders : row.holders) holders.store(1);   // the tile itself, until it is encoded
            row.remaining.store(layer.across);
            if (depth > 0) row.sources_left = std::vector<std::atomic<std::uint32_t>>(layer.across);
        }
        if (layer.written) _tiles_total += std::uint64_t{layer.across} * layer.down;
        if (is_last_layer(size, depth, per_step)) break;
    }
    // A base row is read only with room left for one row of every derived layer and the scratch
    // of every worker, so the rows that free memory can always start.
    for (std::uint32_t d = 1; d < _layers.size(); ++d) _reserve += row_charge(d);
    _reserve += std::uint64_t{_desc.concurrency} *
                std::max(_source->read_scratch_bytes(), REDUCE_SCRATCH_BYTES);
    // RTM Encode_11: the smallest budget this slide can keep to: the pixels of ROWS_HELD rows of
    // every layer, one row's stream room per layer, and every worker's scratch; and at least one
    // base row with the reserve beside it, since a base row is read with no row in flight whatever
    // the budget.
    std::uint64_t working_set = std::uint64_t{_desc.concurrency} * std::max(_source->read_scratch_bytes(), REDUCE_SCRATCH_BYTES);
    for (std::uint32_t d = 0; d < _layers.size(); ++d)
        working_set += (ROWS_HELD - 1) * std::uint64_t{_layers[d].across} * _tile_bytes + row_charge(d);
    _smallest = std::max(working_set, row_charge(0) + _reserve);
    if (_budget < _smallest)
        throw std::runtime_error("a memory budget of " + std::to_string(_budget) + " bytes is below the " +
                                 std::to_string(_smallest) + " bytes this slide needs at once");
    // The schedule: each base row, then every derived row whose last input row is now made.
    std::vector<std::uint32_t> made(_layers.size(), 0);
    for (std::uint32_t base = 0; base < _layers[0].down; ++base) {
        _schedule.push_back({0, base});
        made[0] = base + 1;
        for (std::uint32_t d = 1; d < _layers.size(); ++d)
            while (made[d] < _layers[d].down && rows_read(made[d], _layers[d - 1].down).second < made[d - 1])
                _schedule.push_back({d, made[d]++});
    }
    _scores.resize(std::size_t{_layers.front().across} * _layers.front().down);
    // RTM Encode_11 (FreedOnReduce_45.29): each derived tile waits for every tile of its window below, and each of those
    // is held for it, so a tile's pixels go once the last tile above that reads them is made.
    for (std::uint32_t d = 1; d < _layers.size(); ++d)
        for (std::uint32_t r = 0; r < _layers[d].down; ++r)
            for (std::uint32_t x = 0; x < _layers[d].across; ++x)
                for_each_source({d, r, x}, [this, d, r, x](const TilePlace& source) {
                    _layers[d].rows[r].sources_left[x].fetch_add(1);
                    _layers[source.depth].rows[source.row].holders[source.column].fetch_add(1);
                });
    // RTM Encode_11 (FreedOnReduce_45.29): base rows are admitted against the slide's working set, the least it needs,
    // plus as many rows as keep every worker busy where a row has fewer tiles than workers; the budget is the ceiling
    // above that (D26 amended 2026-12-12). Admitted against the budget alone, rows were read far ahead of the layers
    // above them, each holding its pixels.
    const std::uint32_t rows_for_workers = (_desc.concurrency + _layers[0].across - 1) / _layers[0].across;
    _working_set = _smallest + std::uint64_t{rows_for_workers - 1} * row_charge(0);
}

Encoder_t::~Encoder_t ()
{
    {   // a trainer's completion that comes later finds no encoder
        const std::lock_guard lock(_guard->mutex);
        _guard->encoder = nullptr;
    }
    // An active encode is interrupted first, so dropping the encoder stops it instead of waiting
    // for it to end; a SEALING one completes, since the pool runs its last task.
    auto active = Phase::ACTIVE;
    const bool is_interrupted = _phase.compare_exchange_strong(active, Phase::INTERRUPTED);
    // Every task ends while _pool still names the pool: a task may issue another (infer_samples' runs,
    // a run's tiles), and unique_ptr::reset clears the pointer before the pool's own destructor runs the
    // tasks still pending, so a task issuing then would reach no pool. terminate() joins the workers;
    // wait_until_complete() runs every pending task, each of which finds the encode stopped and issues
    // nothing more.
    if (is_interrupted) _pool->terminate();
    else _pool->wait_until_complete();
    _pool.reset();
    _builder = Iris::File::Builder();                // releases the scratch file's mapping
    if (_phase.load() != Phase::DONE) {
        std::error_code ignored;                     // nothing to report: the file may never have been made
        std::filesystem::remove(_scratch, ignored);
    }
}

void Encoder_t::issue (std::invocable auto&& body)
{
    // Each task runs marked as this encoder's (t_task_of), so a last handle dropped inside it ends the
    // encoder off the pool (make_encoder's deleter).
    const bool is_issued = _pool->issue_task([this, task = std::forward<decltype(body)>(body)]() mutable noexcept {
        const TaskOf marked(this);
        task();
    });
    if (!is_issued) fail("the encoder's thread pool refused a task: it was terminated");
}

// RTM Encode_22: a claim is counted before the phase is read, and a stop is written before the count
// is read (fail, interrupt), both sequentially consistent, so either a claimant sees the encode stopped
// and calls nothing, or the stop sees the claimant, whose return then lets the inference go.
bool Encoder_t::claim_inference () noexcept
{
    _inference_users.fetch_add(1);
    if (_phase.load() == Phase::ACTIVE) return true;
    const ModelInference let_go = returned_inference();   // ends here, and with it whatever the inference held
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

ModelInference Encoder_t::returned_inference () noexcept
{
    const std::uint32_t were_users = _inference_users.fetch_sub(1);
    const Phase phase = _phase.load();
    if (were_users != 1 || !is_done_inferring(phase)) return nullptr;
    return taken_inference();
}

// RTM Encode_22: the inference moved out once; whoever holds what this returns lets it go.
ModelInference Encoder_t::taken_inference () noexcept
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
    _started = std::chrono::steady_clock::now();
    auto ready = Phase::READY;
    const bool is_claimed = _phase.compare_exchange_strong(ready, Phase::ACTIVE);
    if (!is_claimed)
        throw std::runtime_error(std::string("the encoder was already dispatched (") + phase_name(ready) +
                                 "); an encoder encodes once");
    try {
        std::filesystem::remove(_scratch);
        _builder = Iris::File::Builder::create({
            // A compressed tile never outgrows its raw pixels; only written pages cost disk.
            .capacity    = Iris::File::BuilderCreateInfo{}.capacity + _tiles_total * _tile_bytes,
            .filepath    = _scratch,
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
    // The first step runs on the pool, so the caller's thread never does the encode's work: the
    // cipher's fit first when the slide has one (D34), else the main encode.
    _guard->encoder = this;
    if (_cipher.model == EncoderModel::MODEL_NONE) {
        issue([this] { advance(); });
        return;
    }
    issue([this] {
        try {
            fit_samples();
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
void Encoder_t::fit_samples ()
{
    const Layer& finest = _layers.front();
    const std::uint32_t gx = std::min(finest.across, CIPHER_CANDIDATES_ACROSS), gy = std::min(finest.down, CIPHER_CANDIDATES_ACROSS);
    for (std::uint32_t j = 0; j < gy; ++j)
        for (std::uint32_t i = 0; i < gx; ++i)
            _candidates.push_back({.x = static_cast<std::uint32_t>((std::uint64_t{2 * i + 1} * finest.across) / (2 * gx)),
                                   .y = static_cast<std::uint32_t>((std::uint64_t{2 * j + 1} * finest.down) / (2 * gy))});
    _fit_remaining.store(static_cast<std::uint32_t>(_candidates.size()));
    for (std::size_t at = 0; at < _candidates.size(); ++at)
        issue([this, at] {
            try {
                if (_phase.load() != Phase::ACTIVE) return;
                std::vector<std::uint8_t> pixels(_tile_bytes);
                _source->read_tile(_candidates[at].x, _candidates[at].y, pixels);
                _candidates[at].score = tissue_score(focus_pixels(pixels), RECUT_TILE);
            } catch (const std::exception& error) {
                fail(std::string("a candidate tile for the slide's model was not read: ") + error.what());
                return;
            }
            const std::uint32_t were_remaining = _fit_remaining.fetch_sub(1);
            if (were_remaining == 1) choose_samples();   // the last candidate scored chooses
        });
}

void Encoder_t::choose_samples () noexcept
{
    try {
        std::vector<std::uint32_t> order(_candidates.size());
        for (std::uint32_t at = 0; at < order.size(); ++at) order[at] = at;
        std::stable_sort(order.begin(), order.end(), [this](std::uint32_t a, std::uint32_t b) { return _candidates[a].score > _candidates[b].score; });
        for (const std::uint32_t at : order)
            if (_chosen.size() < _cipher.samples && _candidates[at].score > 0.0) _chosen.push_back(at);
        if (_chosen.empty()) {   // glass alone: no tissue to train on, so the slide is written without a cipher
            issue([this] { advance(); });
            return;
        }
        _sample_decoded.resize(_chosen.size());
        _sample_source.resize(_chosen.size());
        _fit_remaining.store(static_cast<std::uint32_t>(_chosen.size()));
        for (std::size_t at = 0; at < _chosen.size(); ++at) issue([this, at] { prepare_sample(at); });
    } catch (const std::exception& error) {
        fail(std::string("the slide's model samples were not chosen: ") + error.what());
    }
}

// RTM Encode_22: a chosen tile read again, compressed as the main encode compresses it and its
// in-focus plane decoded as a viewer decodes it.
void Encoder_t::prepare_sample (std::size_t at) noexcept
{
    try {
        if (_phase.load() != Phase::ACTIVE) return;
        const Candidate& tile = _candidates[_chosen[at]];
        std::vector<std::uint8_t> pixels(_tile_bytes);
        _source->read_tile(tile.x, tile.y, pixels);
        const Buffer stream = compress_tile(_context, _desc.encoding, pixels, _planes, _desc.quality, _desc.subsampling, _desc.effort);
        if (!stream)
            throw std::runtime_error("the sample at tile (" + std::to_string(tile.x) + ", " + std::to_string(tile.y) +
                                     ") of the finest layer did not compress as " + tile_encoding_name(_desc.encoding));
        _sample_decoded[at] = decoded_focus(stream, "the sample at tile (" + std::to_string(tile.x) + ", " + std::to_string(tile.y) + ")");
        _sample_source[at] = rgb_of(focus_pixels(pixels));
    } catch (const std::exception& error) {
        fail(std::string("a sample for the slide's model was not prepared: ") + error.what());
        return;
    }
    const std::uint32_t were_remaining = _fit_remaining.fetch_sub(1);
    if (were_remaining == 1) train_model();   // the last sample prepared trains
}

namespace {
/// The trainer @p cipher asks for: the caller's, or the reference model's, on the parent build's device where the device
/// hooks are built (DeviceTrainer_45.28) and on the CPU otherwise.
ModelTrainer trainer_of (const EncoderCipher& cipher)
{
    switch (cipher.model) {
        case EncoderModel::MODEL_CALLER: return cipher.trainer;
        case EncoderModel::MODEL_NONE:
        case EncoderModel::MODEL_REFERENCE: return reference_trainer(*cipher.precision);
    }
    return reference_trainer(*cipher.precision);   // unreachable: check_cipher refuses a value the enumeration does not hold
}
} // namespace

// RTM Encode_22: the samples handed to the trainer, a quarter of them, every fourth by score, held
// out; the encoder goes on from the trainer's completion.
void Encoder_t::train_model () noexcept
{
    constexpr std::size_t HELD_OUT_EVERY = 4;   // the last of each run of four samples by score is held out
    for (std::size_t at = 0; at < _chosen.size(); ++at) {
        const ModelSample sample {.decoded = _sample_decoded[at], .source = _sample_source[at]};
        (at % HELD_OUT_EVERY == HELD_OUT_EVERY - 1 ? _held_samples : _train_samples).push_back(sample);
    }
    const ModelTrainingInfo info {.tile_length = RECUT_TILE, .train = _train_samples, .held_out = _held_samples,
                                    .concurrency = _desc.concurrency};
    const ModelTrained trained = [guard = _guard](Result result, TrainedModel model) {
        const bool was_called = guard->called.test_and_set();
        if (was_called) return;   // the completion is called once; a second call does nothing
        // RTM Encode_22: an encode still active takes `model`; otherwise it ends with this call's
        // parameters, after the lock below is released, since its inference may hold the encoder's
        // last handle, whose destruction takes the same lock.
        const std::lock_guard lock(guard->mutex);
        if (guard->encoder) guard->encoder->model_trained(result, std::move(model));
    };
    try {
        // RTM Encode_22: an encode that stopped first has let the trainer go, and trains nothing.
        const bool is_ours = take_trainer();
        if (!is_ours) return;
        const ModelTrainer trainer = trainer_of(_cipher);
        // RTM Encode_22: the shared encoder lets go of a caller's trainer before calling it, so a
        // trainer that holds its own Encoder ends no later than this call (style guide, Resources).
        _cipher.trainer = nullptr;
        _training_started = std::chrono::steady_clock::now();
        trainer(info, trained);
    } catch (const std::exception& error) {
        fail(std::string("the slide's model trainer threw: ") + error.what());
    }
}

void Encoder_t::model_trained (const Result& result, TrainedModel&& model) noexcept
{
    if (_phase.load() != Phase::ACTIVE) return;
    if (result.failed()) { fail("the slide's model trainer failed: " + result.message); return; }
    if (model.onnx.empty()) { fail("the slide's model trainer handed back no model"); return; }
    if (model.batch_tiles == 0 || model.batch_tiles > INFERENCE_BATCH_MAX) {
        fail("the slide's model trainer handed back an inference of " + std::to_string(model.batch_tiles) + " tiles a batch; 1 to " +
             std::to_string(INFERENCE_BATCH_MAX) + " (INFERENCE_BATCH_MAX)");
        return;
    }
#if IRIS_SLIDE_ONNX_RUNTIME
    // RTM Encode_24 (ModelChecked_45.22): every model the slide will carry, any trainer's, loaded by ONNX Runtime and held to
    // the contract's form (one input `tiles` and one output `corrections`, binary16, rank 4, 48 channels, the tile's cells
    // or named axes) before it is embedded, so no slide carries a model a reader cannot load.
    try {
        const OnnxModel checked(model.onnx, RECUT_TILE, OnnxDevice::CPU);
    } catch (const std::exception& refused) {
        fail(std::string("the slide's model trainer handed back a model ONNX Runtime refuses: ") + refused.what());
        return;
    }
#endif
    _training_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - _training_started).count();
    _model = std::move(model);
    _infers = static_cast<bool>(_model.correct);
    _batch_tiles = _model.batch_tiles;
    if (!_infers) { issue([this] { fit_codebook(); }); return; }   // a caller's model with no inference: nothing to infer
    const std::size_t finest = _scores.size(), groups = (finest + _batch_tiles - 1) / _batch_tiles;
    try {
        _tile_decoded.resize(finest);
        _tile_source.resize(finest);
        _group_remaining = std::make_unique<std::atomic<std::uint32_t>[]>(groups);
    } catch (const std::exception& error) {
        fail(std::string("the finest tiles' batches were not made: ") + error.what());
        return;
    }
    for (std::size_t group = 0; group < groups; ++group)
        _group_remaining[group].store(static_cast<std::uint32_t>(std::min<std::size_t>(_batch_tiles, finest - group * _batch_tiles)));
    issue([this] { infer_samples(); });
}

// RTM Encode_29: the training samples, then the held-out ones, handed to the inference in batches of
// _batch_tiles; the last run to finish fits the codebook.
void Encoder_t::infer_samples () noexcept
{
    const std::size_t trained = _train_samples.size(), samples = trained + _held_samples.size();
    const std::size_t runs = (samples + _batch_tiles - 1) / _batch_tiles;
    if (runs == 0) { fit_codebook(); return; }
    const std::size_t bytes = Model::tile_bytes(RECUT_TILE);
    // The task issuing the runs holds a claim of its own while it issues, so a run that fails meanwhile
    // cannot let the inference go, and with it the encoder's last handle, before the last run is issued.
    const bool is_claimed = claim_inference();
    if (!is_claimed) return;   // the encode stopped
    try {
        _sample_corrections.resize(samples);
        _sample_charge = std::int64_t(samples * bytes * sizeof(float));   // the corrections as they arrive (D26)
        charge(_sample_charge);
        _sample_runs.store(static_cast<std::uint32_t>(runs));
        for (std::size_t first = 0; first < samples; first += _batch_tiles) {
            auto run = std::make_shared<InferenceRun>();
            run->samples = true;
            run->first = first;
            run->tiles = static_cast<std::uint32_t>(std::min<std::size_t>(_batch_tiles, samples - first));
            run->decoded.reserve(std::size_t{run->tiles} * bytes);
            for (std::size_t at = first; at < first + run->tiles; ++at) {
                const ModelSample& sample = at < trained ? _train_samples[at] : _held_samples[at - trained];
                run->decoded.insert(run->decoded.end(), sample.decoded.begin(), sample.decoded.end());
            }
            issue([this, run] { issue_run(run); });
        }
    } catch (const std::exception& error) {
        fail(std::string("the samples were not handed to the slide's model: ") + error.what());
    }
    const ModelInference let_go = returned_inference();   // ends here, and with it whatever the inference held
}

// RTM Encode_29: a run handed to the inference under a claim, none once the encode has stopped. The
// completion takes the guard's lock only to issue a task (run_inferred): the run goes on in the pool,
// where the encoder lives, and nothing that may hold the encoder's last handle is let go under the lock.
void Encoder_t::issue_run (const std::shared_ptr<InferenceRun>& run) noexcept
{
    try {
        run->corrections.resize(run->decoded.size());
        run->charged = std::int64_t(run->decoded.size() + run->corrections.size() * sizeof(float));
        charge(run->charged);
    } catch (const std::exception& error) {
        fail(std::string("a batch for the slide's model was not made: ") + error.what());
        return;
    }
    const bool is_claimed = claim_inference();
    if (!is_claimed) { charge(-run->charged); return; }   // the encode stopped
    const InferenceBatch batch {.tile_length = RECUT_TILE, .tiles = run->tiles, .decoded = run->decoded, .corrections = run->corrections};
    // The completion returns its share of the run's claim itself, under the guard's lock, so a task the
    // pool discards or refuses after an interrupt loses no share; what that lets go of, the inference
    // and anything it holds, the encoder's last handle among them, ends after the lock is released.
    InferenceDone done = [guard = _guard, run](Result result) noexcept {
        const bool was_completed = run->completed.test_and_set();
        if (was_completed) return;   // the completion is called once; a second call does nothing
        ModelInference let_go;
        {
            const std::lock_guard lock(guard->mutex);
            if (guard->encoder) let_go = guard->encoder->run_inferred(run, std::move(result));
        }
    };
    try {
        _model.correct(batch, std::move(done));
    } catch (const std::exception& error) {
        const bool was_completed = run->completed.test_and_set();
        fail(std::string("the slide's model inference threw: ") + error.what());
        // No completion will come: its share of the claim goes here.
        const ModelInference completion_let_go = was_completed ? ModelInference {} : run_let_go(*run);
    }
    const ModelInference let_go = run_let_go(*run);   // the call's share; what it lets go of ends here
}

// Under the guard's lock: the run goes on in the pool, and the completion's share of its claim is
// returned, what that lets go of handed back to be let go of after the lock.
ModelInference Encoder_t::run_inferred (const std::shared_ptr<InferenceRun>& run, Result result) noexcept
{
    issue([this, run, result = std::move(result)] { run_finished(run, result); });
    return run_let_go(*run);
}

ModelInference Encoder_t::run_let_go (InferenceRun& run) noexcept
{
    const std::uint32_t were_holders = run.holders.fetch_sub(1);
    if (were_holders != 1) return nullptr;
    return returned_inference();
}

// RTM Encode_29: a completed run in the pool: the samples' corrections kept for the codebook, or each
// finest tile scored on a task of its own. It holds no share of the claim: the completion returned it.
void Encoder_t::run_finished (const std::shared_ptr<InferenceRun>& run, const Result& result) noexcept
{
    const bool is_ok = result.succeeded() && _phase.load() == Phase::ACTIVE;
    if (result.failed()) fail("the slide's model inference failed: " + result.message);
    bool is_last_sample_run = false;
    if (is_ok && run->samples) {
        const std::size_t bytes = Model::tile_bytes(RECUT_TILE);
        try {
            for (std::uint32_t tile = 0; tile < run->tiles; ++tile) {
                const auto from = run->corrections.begin() + static_cast<std::ptrdiff_t>(tile * bytes);
                _sample_corrections[run->first + tile].assign(from, from + static_cast<std::ptrdiff_t>(bytes));
            }
        } catch (const std::exception& error) {
            fail(std::string("the samples' corrections were not kept: ") + error.what());
            return;
        }
        charge(-run->charged);
        is_last_sample_run = _sample_runs.fetch_sub(1) == 1;
    } else if (is_ok) {
        run->unfinished.store(run->tiles);
        for (std::uint32_t tile = 0; tile < run->tiles; ++tile) issue([this, run, tile] { finish_tile(run, tile); });
    }
    if (is_last_sample_run) fit_codebook();
}

// RTM Encode_23: the codebook fitted to the model's residual on the training samples, when the
// slide has one plane and the model came with its inference; then the main encode.
void Encoder_t::fit_codebook () noexcept
{
    try {
        if (_phase.load() != Phase::ACTIVE) return;   // the encode stopped
        // RTM Encode_29: the model's inference of the samples, made by infer_samples' runs: the training
        // samples' first, then the held-out samples'; none for a caller's model with no inference.
        const std::span<const std::vector<float>> inferred(_sample_corrections);
        const std::span<const std::vector<float>> trained = _infers ? inferred.first(_train_samples.size()) : inferred;
        const std::span<const std::vector<float>> held = _infers ? inferred.subspan(_train_samples.size()) : inferred;
#if IRIS_SLIDE_ONNX_RUNTIME
        // RTM Encode_24: the model run through ONNX Runtime before anything is fitted to it or embedded.
        if (_cipher.validate)
            (void)validate_model(_model, _held_samples.empty() ? _train_samples : _held_samples, _held_samples.empty() ? trained : held,
                                 RECUT_TILE);
#endif
        // RTM Encode_25: the held-out samples scored before and after the model, for the log.
        if (_infers) {   // a caller's model with no inference is not scored
            for (std::size_t at = 0; at < _held_samples.size(); ++at) {
                const ModelSample& sample = _held_samples[at];
                Fidelity::add(_held_decoded, Fidelity::score(sample.decoded, sample.source, RECUT_TILE));
                Fidelity::add(_held_model, drawn_score(sample.decoded, held[at], nullptr, {}, sample.source, RECUT_TILE));
            }
        }
        if (_cipher.codebook_entries >= 2 && _planes == 1 && _infers) {
            _codebook = fit_cipher_codebook(_train_samples, trained, RECUT_TILE, _cipher.codebook_entries, _cipher.codebook_lambda,
                                            _desc.concurrency);
            _coded.resize(std::size_t{_layers.front().across} * _layers.front().down);
        }
    } catch (const std::exception& error) {
        fail(std::string("the slide's model was not taken: ") + error.what());
        return;
    }
    // The samples' pixels are not needed again.
    std::vector<std::vector<std::uint8_t>>().swap(_sample_decoded);
    std::vector<std::vector<std::uint8_t>>().swap(_sample_source);
    _train_samples.clear();
    _held_samples.clear();
    std::vector<std::vector<float>>().swap(_sample_corrections);
    charge(-_sample_charge);
    advance();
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

// RTM Encode_23, Encode_25: a finest-layer tile decoded as a viewer decodes it once it is compressed,
// and scored against its source as decoded, with the model and as drawn with the codebook; its
// indices picked and coded meanwhile. A Z-stack's tile is scored on its in-focus plane, the one
// Iris-Slide shows (shown_plane), as a viewer opens it (decided 2026-12-03).
void Encoder_t::score_tile (std::uint32_t x, std::uint32_t r, std::span<const std::uint8_t> pixels, const Buffer& stream)
{
    auto decoded_rgb = decoded_focus(stream, "finest-layer tile (" + std::to_string(x) + ", " + std::to_string(r) + ")");
    auto source_rgb = rgb_of(focus_pixels(pixels));
    const std::size_t at = std::size_t{r} * _layers.front().across + x;
    TileScores& scores = _scores[at];
    scores.decoded = Fidelity::score(decoded_rgb, source_rgb, RECUT_TILE);
    const std::array<Fidelity::Score*, 1> decoded_score {&scores.decoded};
    add_ssim(decoded_rgb, source_rgb, decoded_score);
    if (_model.onnx.empty() || !_infers) return;   // no model, or a caller's model with no inference
    // RTM Encode_29: the tile kept in its own slot until its group's run is made; the tile that ends
    // its group makes the run and hands it to the inference, and the tile is scored from the run's
    // completion (finish_tile).
    const std::int64_t held = std::int64_t(decoded_rgb.size() + source_rgb.size());
    charge(held);
    _tile_decoded[at] = std::move(decoded_rgb);
    _tile_source[at] = std::move(source_rgb);
    _scoring.fetch_add(1);
    const std::size_t group = at / _batch_tiles;
    const std::uint32_t were_remaining = _group_remaining[group].fetch_sub(1);
    if (were_remaining != 1) return;   // another tile of the group is still to come
    auto run = std::make_shared<InferenceRun>();
    run->first = group * _batch_tiles;
    run->tiles = static_cast<std::uint32_t>(std::min<std::size_t>(_batch_tiles, _scores.size() - run->first));
    if (run->tiles == 1) {
        run->decoded = std::move(_tile_decoded[at]);
    } else {
        run->decoded.reserve(std::size_t{run->tiles} * Model::tile_bytes(RECUT_TILE));
        for (std::size_t tile = run->first; tile < run->first + run->tiles; ++tile) {
            run->decoded.insert(run->decoded.end(), _tile_decoded[tile].begin(), _tile_decoded[tile].end());
            std::vector<std::uint8_t>().swap(_tile_decoded[tile]);
        }
    }
    charge(-std::int64_t(run->decoded.size()));   // the slots' decoded tiles, now the run's, which charges them again
    issue_run(run);
}

// RTM Encode_25 (ScoreOnce_45.5): SSIM through ONNX Runtime, the tiles of one stage or more in one run.
void Encoder_t::add_ssim (std::span<const std::uint8_t> images, std::span<const std::uint8_t> sources,
                          std::span<Fidelity::Score* const> into) const
{
#if IRIS_SLIDE_ONNX_RUNTIME
    if (!_ssim) return;
    std::vector<double> sums(into.size());
    _ssim->sums(images, sources, sums);
    for (std::size_t at = 0; at < into.size(); ++at) {
        into[at]->ssim_sum += sums[at];
        into[at]->ssim_windows += _ssim->windows();
    }
#else
    static_cast<void>(images);
    static_cast<void>(sources);
    static_cast<void>(into);
#endif
}

// RTM Encode_23, Encode_25, Encode_29: a finest tile scored with the model and as drawn with the
// codebook, its indices picked and coded, from its run's corrections; the last tile scored lets the
// encode seal.
void Encoder_t::finish_tile (const std::shared_ptr<InferenceRun>& run, std::uint32_t tile) noexcept
{
    const std::size_t at = run->first + tile, bytes = Model::tile_bytes(RECUT_TILE);
    try {
        if (_phase.load() == Phase::ACTIVE) {
            const auto decoded = std::span<const std::uint8_t>(run->decoded).subspan(tile * bytes, bytes);
            const auto corrections = std::span<const float>(run->corrections).subspan(tile * bytes, bytes);
            const std::vector<std::uint8_t>& source = _tile_source[at];
            TileScores& scores = _scores[at];
            // RTM Encode_25 (DrawnOnce_45.24): each stage's PSNR scored as its values are drawn; the drawn tiles themselves
            // made only for SSIM, the stages one after another so their SSIM is one run.
            scores.model = drawn_score(decoded, corrections, nullptr, {}, source, RECUT_TILE);
            std::vector<std::uint16_t> indices;
            if (_codebook) {
                CodedTile coded = code_tile(*_codebook, corrections, decoded, source, RECUT_TILE, _cipher.codebook_lambda, CIPHER_LANES_DEFAULT);
                scores.drawn = drawn_score(decoded, corrections, &_codebook->fitted, coded.indices, source, RECUT_TILE);
                indices = std::move(coded.indices);   // scored; the lanes alone are kept
                _coded[at] = std::move(coded);
            }
            if (_cipher.log_ssim) {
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
        }
    } catch (const std::exception& error) {
        fail(std::string("finest-layer tile ") + std::to_string(at) + " was not scored: " + error.what());
    }
    charge(-std::int64_t(_tile_source[at].size()));
    std::vector<std::uint8_t>().swap(_tile_source[at]);
    const std::uint32_t were_unfinished = run->unfinished.fetch_sub(1);
    if (were_unfinished == 1) charge(-run->charged);
    const std::uint64_t were_scoring = _scoring.fetch_sub(1);
    if (were_scoring == 1) advance();
}

// RTM Encode_22: the slide's cipher laid down by the encode's own Builder after the tiles and before
// the tile table that points at it, so the slide is written and sealed once with its cipher (D33):
// FILE_REVISION stays 0, and no reader sees the slide without it. Its CIPHER block's offset, or
// NULL_OFFSET for a slide without a model.
Iris::File::Offset Encoder_t::lay_down_cipher ()
{
    if (_model.onnx.empty()) return Iris::File::constants::NULL_OFFSET;   // no model: the slide is sealed without a cipher
    std::vector<std::uint8_t> values;
    std::vector<Iris::File::CipherTileLanes> tiles;
    Iris::File::CipherCodebookInfo book {};
    if (_codebook) {
        const auto& halves = _codebook->fitted.values;
        values.resize(halves.size() * sizeof(std::uint16_t));   // little-endian, as IFE stores it
        for (std::size_t at = 0; at < halves.size(); ++at)
            Iris::File::store<std::uint16_t>(&values[at * sizeof(std::uint16_t)], halves[at]);
        tiles.reserve(_coded.size());
        for (const CodedTile& tile : _coded) tiles.emplace_back(tile.lanes);
        book = {.k = _codebook->fitted.entries, .d = Codebook::VALUES,
                .role = Iris::File::constants::CodebookRoles::CODEBOOK_ROLE_ADDED_AFTER_MODEL,
                .dtype = Iris::File::constants::CodebookDtypes::CODEBOOK_FP16, .multiplier = 1.F, .values = values,
                .precision = _codebook->fitted.precision, .frequencies = _codebook->fitted.frequencies, .tiles = tiles};
    }
    const auto layer = static_cast<std::uint16_t>(finest_ife_layer());
    const Iris::File::CipherEntryInfo entry {.firstLayer = layer, .lastLayer = layer,
                                             .contract = Iris::File::constants::ModelContracts::MODEL_CONTRACT_RGB_CORRECTIONS,
                                             .model = _model.onnx, .codebook = _codebook ? &book : nullptr};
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
        if (layer->written) written.push_back(&*layer);
    Iris::Extent extent {.width  = static_cast<std::uint32_t>(_layers.front().size.width),
                         .height = static_cast<std::uint32_t>(_layers.front().size.height)};
    float scale = 1.f;
    for (std::size_t l = 0; l < written.size(); ++l, scale *= float(_desc.layer_step))
        extent.layers.push_back({.xTiles = written[l]->across, .yTiles = written[l]->down, .scale = scale,
                                 .downsample = float(std::pow(double(_desc.layer_step), double(written.size() - 1 - l)))});
    return extent;
}

void Encoder_t::advance () noexcept
{
    _advance_requests.fetch_add(1);
    const bool is_claimed_elsewhere = _advancing.exchange(true);
    if (is_claimed_elsewhere) return;                // the claimant will see the request
    for (;;) {
        _advance_requests.store(0);
        try {
            const bool is_active = _phase.load() == Phase::ACTIVE;
            if (is_active) step();
        } catch (const std::exception& error) {
            fail(error.what());
        }
        _advancing.store(false);
        // A request that arrived after the store is taken here, unless another thread claimed it.
        if (_advance_requests.load() == 0) return;
        const bool is_reclaimed_elsewhere = _advancing.exchange(true);
        if (is_reclaimed_elsewhere) return;
    }
}

bool Encoder_t::is_base_row_admitted () const noexcept
{
    if (_next_base >= _layers[0].down) return false;
    // With no row in flight, no memory will be freed without this one: it is read whatever the
    // budget, so an encode always progresses. The comparison is unsigned, so a budget of
    // UINT64_MAX means no limit.
    const std::uint64_t resident = std::uint64_t(std::max<std::int64_t>(0, _resident.load()));
    // RTM Encode_11: under memory pressure the limit falls toward the slide's least (D26).
    const std::uint64_t limit = std::min(pressured_budget(_budget, _smallest, _pressure), _working_set);
    return _rows_in_flight == 0 || resident + row_charge(0) + _reserve <= limit;
}


void Encoder_t::read_pressure () noexcept
{
    const auto now = std::chrono::steady_clock::now();
    if (now - _pressure_read < MEMORY_PRESSURE_INTERVAL) return;
    _pressure = _probe();
    _pressure_read = now;
}

void Encoder_t::step ()
{
    read_pressure();
    // 1. Write every row that is done, in schedule order (D24): writing a base row ends its flight.
    while (_next_write < _schedule.size() &&
           _layers[_schedule[_next_write].depth].rows[_schedule[_next_write].row].stage.load() == Row::Stage::DONE)
        write(_schedule[_next_write++]);
    // 2. Then start base rows as the working set allows. After the writes, so the step that ends the last row in
    //    flight starts the next itself: every tile above the base is made inline by the worker that completes its
    //    window (make_tile), so no other task would call advance() again to start it.
    while (is_base_row_admitted()) start_base_row(_next_base++);
    // RTM Encode_29: the slide is sealed once every finest tile handed to the inference is scored too.
    if (_next_write == _schedule.size() && _scoring.load() == 0) finish();
}

/// A row's tiles go to the pool as tasks, one per tile; the pool's lock-free queue hands each to
/// one worker, which makes the whole tile on its own thread: a base tile is read, decoded,
/// re-cut and compressed (make_tile), a derived tile reduced and compressed.
void Encoder_t::start_base_row (std::uint32_t r)
{
    Row& row = _layers[0].rows[r];
    row.stage.store(Row::Stage::WORKING);
    ++_rows_in_flight;
    charge(std::int64_t(row_charge(0)));
    for (std::uint32_t x = 0; x < _layers[0].across; ++x)
        issue([this, r, x] { base_tile_task(r, x); });
}

void Encoder_t::base_tile_task (std::uint32_t r, std::uint32_t x) noexcept
{
    // RTM Encode_11 (FreedOnReduce_45.29): the base tile, then each tile above it that its completion readies, and so
    // on up the pyramid, all on this worker: the encode's workers are equals, so generating a tile here costs what
    // queueing it would. A list, so the pyramid's height never deepens the stack (no recursion).
    std::vector<TilePlace> ready {{0, r, x}};
    while (!ready.empty()) {
        const TilePlace tile = ready.back();
        ready.pop_back();
        if (!make_tile(tile, ready)) return;
    }
}

bool Encoder_t::make_tile (const TilePlace& tile, std::vector<TilePlace>& ready) noexcept
{
    const auto [depth, r, x] = tile;
    try {
        if (_phase.load() != Phase::ACTIVE) return false;
        Row& row = _layers[depth].rows[r];
        // 1. The scratch this tile holds while it is made, charged for as long as it is held; a derived tile's own
        //    pixels and stream room charged now, as a base row's are when it starts (row_charge).
        const std::int64_t scratch = std::int64_t(depth == 0 ? _source->read_scratch_bytes() : REDUCE_SCRATCH_BYTES);
        charge(scratch);
        struct Uncharge { Encoder_t* encoder; std::int64_t bytes; ~Uncharge() { encoder->charge(-bytes); } } uncharge {this, scratch};
        if (depth > 0) charge(std::int64_t(row_charge(depth) / _layers[depth].across));
        row.pixels[x].resize(_tile_bytes);
        if (depth == 0) {
            // 2a. A base tile is read from the source.
            _source->read_tile(x, r, row.pixels[x]);
        } else {
            // 2b. A derived tile is reduced 2x from its window below, each plane on its own: its region gathered from
            //     the same plane of the layer below, reduced, and what lies beyond this layer's extent made white. A
            //     layer step of 4 is two such reductions, through a layer that is reduced from and never written.
            const Layer& below = _layers[depth - 1];
            std::vector<std::uint8_t> region(std::size_t{REDUCE_REGION} * REDUCE_REGION * RGBA_BYTES);
            for (std::uint32_t plane = 0; plane < _planes; ++plane) {
                gather_region(below.size, x, r,
                              [&below, plane](std::uint32_t tx, std::uint32_t ty) {
                                  return std::span<const std::uint8_t>(below.rows[ty].pixels[tx]).subspan(plane * TILE_BYTES, TILE_BYTES);
                              },
                              region);
                const auto out = std::span<std::uint8_t>(row.pixels[x]).subspan(plane * TILE_BYTES, TILE_BYTES);
                reduce_2x(region, out);
                whiten_beyond(_layers[depth].size, x, r, out);
            }
            // 3. Reduced: this tile lets go of its window; each tile whose last reader it was is freed now.
            for_each_source(tile, [this](const TilePlace& source) { let_go_of_pixels(source); });
        }
        // 4. A written layer's tile is encoded, its stream's room settled to the stream's size; a base tile is scored.
        if (_layers[depth].written) {
            row.streams[x] = compress_tile(_context, _desc.encoding, row.pixels[x], _planes, _desc.quality, _desc.subsampling, _desc.effort);
            if (!row.streams[x]) throw std::runtime_error("tile (" + std::to_string(x) + ", " + std::to_string(r) +
                                                          ") of layer " + std::to_string(depth) + " did not compress");
            charge(std::int64_t(row.streams[x]->size()) - std::int64_t(_tile_bytes));
            if (depth == 0) score_tile(x, r, row.pixels[x], row.streams[x]);
        }
        // 5. The tile's own use of its pixels is over; the tiles above that read them hold them still.
        let_go_of_pixels(tile);
        // 6. Tick each tile above whose window holds this one; a tile this completes is made next, on this worker.
        if (depth + 1 < _layers.size())
            for_each_reader(tile, [this, &ready](const TilePlace& reader) {
                const std::uint32_t were_left = _layers[reader.depth].rows[reader.row].sources_left[reader.column].fetch_sub(1);
                if (were_left == 1) ready.push_back(reader);
            });
    } catch (const std::exception& error) {
        fail(error.what());
        return false;
    }
    tile_done(depth, r);
    return true;
}

void Encoder_t::let_go_of_pixels (const TilePlace& tile) noexcept
{
    // RTM Encode_11 (FreedOnReduce_45.29): the last holder frees the pixels and uncharges them.
    Row& row = _layers[tile.depth].rows[tile.row];
    const std::uint32_t were_holding = row.holders[tile.column].fetch_sub(1);
    if (were_holding != 1) return;   // a tile above still reads them
    std::vector<std::uint8_t>().swap(row.pixels[tile.column]);
    charge(-std::int64_t(_tile_bytes));
}

void Encoder_t::tile_done (std::uint32_t depth, std::uint32_t r) noexcept
{
    Row& row = _layers[depth].rows[r];
    const std::uint32_t were_remaining = row.remaining.fetch_sub(1);
    if (were_remaining != 1) return;                 // another tile of the row is still working
    row.stage.store(Row::Stage::DONE);
    advance();
}

void Encoder_t::write (const Job& job)
{
    Layer& layer = _layers[job.depth];
    Row& row = layer.rows[job.row];
    if (layer.written) {
        // IFE numbers written layers from the lowest resolution.
        const std::uint32_t per_step = reductions_per_step(_desc.layer_step);
        const auto ife_layer = static_cast<std::uint32_t>((_layers.size() - 1) / per_step - job.depth / per_step);
        for (std::uint32_t x = 0; x < layer.across; ++x) {
            Buffer& stream = row.streams[x];
            _builder.append_tile(ife_layer, job.row * layer.across + x,
                                 static_cast<const BYTE*>(stream->data()), stream->size(), z_planes());
            charge(-std::int64_t(stream->size()));
            stream = nullptr;
        }
        _tiles_written.fetch_add(layer.across);
    }
    // The row's pixels went tile by tile as their last readers were made (let_go_of_pixels); writing frees its streams.
    row.stage.store(Row::Stage::WRITTEN);
    if (job.depth == 0) --_rows_in_flight;
}


void Encoder_t::finish ()
{
    auto active = Phase::ACTIVE;
    const bool is_sealing = _phase.compare_exchange_strong(active, Phase::SEALING);
    if (!is_sealing) return;                         // interrupted or failed meanwhile
    // RTM Encode_22: every tile is drawn, so the model's inference, which a caller's trainer may have
    // built over its own state, goes once no run holds a claim on it: now, or when the last claim is
    // returned (returned_inference), since a run whose completion came first may still be returning from
    // its call. The cipher is laid down from the model's ONNX bytes alone.
    if (_inference_users.load() == 0) (void)taken_inference();   // the taken inference ends at once
    release_trainer();   // a trainer never called (no model, no tissue) goes too
    using namespace Iris::File::Serialization;
    // The structure after the tiles, as IFE lays it out: the source's measurements (D2) and the
    // caller's attributes (D10); no associated images.
    const auto& measured = _source->measurements();
    const float to_lowest = float(1u << (_layers.size() - 1));   // the lowest layer's downsample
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
    const Offset metadata_at = _builder->claim(METADATA::header_size);
    const Offset icc_at = measured.icc_profile.empty() ? NULL_OFFSET :
        _builder->append(IccProfileCreateInfo{.bytes = reinterpret_cast<const BYTE*>(measured.icc_profile.data()),
                                              .count = measured.icc_profile.size()});
    // RTM Identity_07: the caller's I2S pairs are the slide's one attributes block (D10).
    Offset attributes_at = NULL_OFFSET;
    if (!_desc.attributes.empty()) {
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
        attributes_at = _builder->append(AttributesCreateInfo{
            .FORMAT       = static_cast<Iris::File::constants::MetadataFormats>(_desc.attributes.type),
            .VERSION      = _desc.attributes.version,
            .SIZES_OFFSET = sizes_at,
            .BYTES_OFFSET = bytes_at});
    }
    const Version codec = get_codec_version();
    _builder->fill(metadata_at, MetadataCreateInfo{
        .CODEC_MAJOR       = static_cast<std::uint16_t>(codec.major),
        .CODEC_MINOR       = static_cast<std::uint16_t>(codec.minor),
        .CODEC_BUILD       = static_cast<std::uint16_t>(codec.build),
        .ATTRIBUTES_OFFSET = attributes_at,
        .ICC_COLOR_OFFSET  = icc_at,
        // IFE normalises both to layer scale 1, the lowest resolution.
        .MICRONS_PIXEL     = float(measured.microns_per_pixel) * to_lowest,
        .MAGNIFICATION     = float(measured.magnification) / to_lowest,
        .MICRONS_PLANE     = float(measured.microns_between_planes),   // RTM Encode_13; 0 for one plane
    });
    // RTM Encode_27: IFE's Builder fills the file summary it reserved after the header, its cipher run
    // the placement append_cipher returned (none for a slide without a cipher).
    _builder.finalize({.tileTable = table_at, .metadata = metadata_at, .cipher = _cipher_run});
    _builder = Iris::File::Builder();   // the mapping is released before the rename
    std::filesystem::rename(_scratch, _file);
    write_log();
    _phase.store(Phase::DONE);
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
        case EncoderModel::MODEL_REFERENCE: return is_device_hooks_built() ? "device" : "cpu";
        case EncoderModel::MODEL_CALLER:    return "caller";
    }
    return "none";   // unreachable: check_cipher refuses a value the enumeration does not hold
}

// RTM Encode_29 (DeviceInference_45.27)
/// The log's name for what ran the slide's model: the parent build's device or ONNX Runtime for the reference model, the
/// caller's own inference, or none when the model came without one.
std::string Encoder_t::inference_name () const
{
    if (!_infers) return "none";
    if (_cipher.model == EncoderModel::MODEL_CALLER) return "caller";
    return is_device_hooks_built() ? "device" : "onnx_runtime";
}

// RTM Encode_25: `key = value` lines beside the slide, `<source stem>.<encoding>.log`, written to a
// partial file and renamed into place, so no reader sees half a log. The finest layer's PSNR, and its SSIM when asked for,
// against the source as decoded, with the model and as drawn with the codebook; `final_*` repeats
// the last of these the slide carries.
void Encoder_t::write_log () const
{
    Fidelity::Score decoded, model, drawn;
    std::uint64_t index_bytes = 0;
    for (const TileScores& tile : _scores) {
        Fidelity::add(decoded, tile.decoded);
        Fidelity::add(model, tile.model);
        Fidelity::add(drawn, tile.drawn);
    }
    for (const CodedTile& tile : _coded)   // the lanes as coded; `bytes` is the coder's scratch
        for (const auto& lane : tile.lanes) index_bytes += lane.size();
    const bool has_scored_model = model.values != 0, has_codebook = drawn.values != 0;
    const Fidelity::Score* final_score = &decoded;   // the last stage the slide carries
    if (has_scored_model) final_score = &model;
    if (has_codebook) final_score = &drawn;
    std::vector<std::pair<std::string, std::string>> lines {
        {"slide", _file.filename().string()},
        {"encoding", std::string(encoding_word(_desc.encoding))},
        {"quality", std::to_string(_desc.quality)},
        {"trainer", trainer_name()},
        {"finest_tiles", std::to_string(_scores.size())},
    };
    if (!_model.onnx.empty()) {
        lines.emplace_back("training_seconds", decimals(_training_seconds, SECONDS_DIGITS));
        lines.emplace_back("inference", inference_name());
        // The reference model's precision (D41); a caller's model brings its own, which the log does not know.
        if (_cipher.model == EncoderModel::MODEL_REFERENCE)
            lines.emplace_back("model_precision", std::string(precision_name(*_cipher.precision)));
        lines.emplace_back("held_out_decoded_psnr_db", decimals(Fidelity::psnr(_held_decoded), DB_DIGITS));
        lines.emplace_back("held_out_network_psnr_db", decimals(Fidelity::psnr(_held_model), DB_DIGITS));
    }
    if (_codebook) {
        const double cells = double(_scores.size()) * Model::cells_of(RECUT_TILE);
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
    lines.emplace_back("final_psnr_db", decimals(Fidelity::psnr(*final_score), DB_DIGITS));
    if (_cipher.log_ssim) lines.emplace_back("final_ssim", decimals(Fidelity::ssim(*final_score), SSIM_DIGITS));
    lines.emplace_back("slide_bytes", std::to_string(std::filesystem::file_size(_file)));
    lines.emplace_back("encode_seconds",
                       decimals(std::chrono::duration<double>(std::chrono::steady_clock::now() - _started).count(), SECONDS_DIGITS));
    std::filesystem::path log = _file;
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
    const bool is_reported = _failure_claimed.test_and_set();
    if (is_reported) return;                         // the first failure is the one reported
    const std::size_t kept = std::min(why.size(), _error.size() - 1);
    std::memcpy(_error.data(), why.data(), kept);
    _error[kept] = '\0';
    for (Phase from : {Phase::ACTIVE, Phase::SEALING}) {
        const bool is_failed = _phase.compare_exchange_strong(from, Phase::FAILED);
        if (!is_failed) continue;
        // RTM Encode_22: no task calling the caller's inference: it goes now; else the last to return lets it go.
        if (_inference_users.load() == 0) (void)taken_inference();   // the taken inference ends at once
        release_trainer();
        return;
    }
}

void Encoder_t::charge (std::int64_t bytes) noexcept
{
    const std::int64_t now = _resident.fetch_add(bytes) + bytes;
    for (std::int64_t peak = _peak.load(); now > peak;) {   // a failed exchange reloads peak
        const bool is_raised = _peak.compare_exchange_weak(peak, now);
        if (is_raised) return;
    }
}

EncoderProgress Encoder_t::snapshot () const
{
    const Phase phase = _phase.load();
    return {.state               = public_state(phase),
            .fraction            = float(_tiles_written.load()) / float(_tiles_total),
            .file                = _file,
            .error               = phase == Phase::FAILED ? std::string(_error.data()) : std::string(),
            .resident_bytes      = std::uint64_t(std::max<std::int64_t>(0, _resident.load())),
            .peak_resident_bytes = std::uint64_t(std::max<std::int64_t>(0, _peak.load())),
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
    if (_inference_users.load() == 0) (void)taken_inference();   // the taken inference ends at once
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
    // change today (libjpeg-turbo's optimised Huffman tables are not set), so it takes EFFORT_MIN alone.
    if (desc.effort > EFFORT_MAX)
        throw std::runtime_error("effort " + std::to_string(int(desc.effort)) + " is outside " + std::to_string(int(EFFORT_MIN)) +
                                 "-" + std::to_string(int(EFFORT_MAX)));
    if (desc.effort != EFFORT_MIN && desc.encoding != TILE_ENCODING_AV1)
        throw std::runtime_error("effort " + std::to_string(int(desc.effort)) + " is refused for " + tile_encoding_name(desc.encoding) +
                                 ", whose encode sets nothing an effort changes today; only AV1 tiles take an effort above " + std::to_string(int(EFFORT_MIN)));
    // RTM Encode_13: AV1 tiles are 4:2:0 alone (D22), so another chroma is refused before it could
    // be written as something else.
    if (desc.encoding == TILE_ENCODING_AV1 && desc.subsampling != SUBSAMPLE_420)
        throw std::runtime_error("AV1 tiles are 4:2:0 (subsampling 420); subsampling " +
                                 std::string(subsampling_name(desc.subsampling)) + " is refused");
    if (desc.concurrency == 0) throw std::runtime_error("concurrency 0 is refused: an encode needs at least 1 worker thread");
    if (!std::filesystem::is_directory(desc.destination))
        throw std::runtime_error("the destination " + desc.destination.string() + " is not a folder");
}

/// The encoder for @p source, after the descriptor's checks and the source's; throws naming the value refused.
Encoder make_encoder (const EncoderDesc& desc, const EncoderCipher& cipher, std::unique_ptr<Source> source, PressureProbe probe)
{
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
    if (source->size().width == 0 || source->size().height == 0)
        throw std::runtime_error("the source is " + std::to_string(source->size().width) + " x " +
                                 std::to_string(source->size().height) + " pixels; an empty slide is not encoded");
    const std::uint64_t budget = desc.memory_budget ? desc.memory_budget : physical_memory() / BUDGET_DIVISOR;
    // RTM Encode_22: an encoder whose last handle drops inside one of its own tasks (a caller's callback
    // let go that held the handle) ends on a thread of its own: its destructor joins the pool, the
    // worker that dropped it among them, before any member goes, and the pool's destructor must not
    // run on one of its own workers. The thread's callable owns the encoder and is destroyed on that
    // thread; a thread that cannot start terminates the process (noexcept), since the encoder can be
    // destroyed nowhere else. The thread is detached because nothing outlives the encoder to join it:
    // a process that exits while it runs ends the destruction there, the operating system releasing
    // the pool's threads and the scratch file's mapping, and the encode's hidden `.partial` file stays
    // in the destination, as after a crash, until the next encode of that source removes it first.
    const auto end = [](Encoder_t* encoder) noexcept {
        std::unique_ptr<Encoder_t> owned(encoder);
        if (t_task_of != encoder) return;   // owned ends the encoder here
        std::thread([ended = std::move(owned)]() noexcept {}).detach();
    };
    auto made = std::make_unique<Encoder_t>(desc, cipher, std::move(source), budget, probe);   // refuses a budget below the slide's working set
    return Encoder(made.release(), end);   // shared_ptr calls end on the encoder if it cannot allocate its count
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
    return at_boundary("encoder_output_name", [&name, &source, encoding] { name = file_name(source, encoding); });
}

Result create_encoder (const EncoderDesc& desc, Encoder& encoder) noexcept
{
    return create_encoder(desc, EncoderCipher {}, encoder);   // the reference model's cipher (D33)
}

// RTM Encode_22
Result create_encoder (const EncoderDesc& desc, const EncoderCipher& cipher, Encoder& encoder) noexcept
{
    return at_boundary("create_encoder", [&desc, &cipher, &encoder] {
        check_desc(desc);       // refused before the source is opened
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
