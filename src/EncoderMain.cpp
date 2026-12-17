// Copyright (c) 2025 Iris Developers, 2026 Aptix Bio
//
/**
 * @file EncoderMain.cpp
 * @brief IrisSlideEncoder: encode a whole-slide image as an Iris slide (.iris) from the command line.
 *
 * The encoder is Iris-Slide's (ARCHITECTURE D14): it reads a DICOM whole-slide instance (JPEG,
 * JPEG 2000 or HTJ2K frames), derives every lower layer by a bicubic reduction and writes
 * <source stem>.<encoding>.iris, by default AV1 tiles at quality 80 with the slide's cipher. This file only parses
 * arguments and reports progress.
 *
 * The Iris Slide Encoder is licensed under the MIT software license.
 */
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <format>
#include <iomanip>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

#if defined(_WIN32)
#define NOMINMAX
#include <io.h>
#include <windows.h>
#else
#include <sys/ioctl.h>
#include <unistd.h>
#endif

#include "IrisSlideCore.hpp"
#include "IrisSlideEncoderCipher.hpp"
#include "IrisSlideEncoderOptions.hpp"

// RTM Encode_09

namespace {
// RTM Encode_31 (EncodeProgressPrint_45.35): the progress line is redrawn in place on a terminal, and written whole,
// less often, into a pipe or a file, where each line stays.
constexpr auto TERMINAL_INTERVAL = std::chrono::seconds(1);    // between redraws of the progress line on a terminal
constexpr auto PIPE_INTERVAL = std::chrono::seconds(10);       // between progress lines written to a pipe or a file
constexpr auto POLL_INTERVAL = std::chrono::milliseconds(5);   // between checks that the encode ended
constexpr int COLUMNS_UNKNOWN = 80;      // a terminal's width when it does not say
constexpr int PIPE_BAR_WIDTH = 20;       // the bar's width in a pipe or a file
constexpr int BAR_WIDTH_MIN = 10;
constexpr int BAR_SHARE = 2;             // a terminal's bar takes at most 1 / BAR_SHARE of its width
constexpr int BAR_BRACKETS = 2;          // the bar's '[' and ']'
// The terminal's last column is left empty: a character written there moves the cursor onto the next line on some
// consoles, and the next redraw in place would then start a line too low.
constexpr int LAST_COLUMN = 1;
constexpr double PERCENT = 100.0;
constexpr std::chrono::seconds::rep SECONDS_PER_MINUTE = 60;
// The bar's filled cell: a full block where the terminal reads UTF-8; '#' on Windows, whose console code page may not.
#if defined(_WIN32)
constexpr std::string_view BAR_FILLED = "#";
#else
constexpr std::string_view BAR_FILLED = "\u2588";
#endif
constexpr double BYTES_PER_GIB = 1024.0 * 1024.0 * 1024.0;
constexpr std::uint64_t BYTES_PER_MIB = 1024 * 1024;

// Exit codes: 0 done, 1 the encode failed, 2 the arguments were wrong.
constexpr int EXIT_DONE = 0, EXIT_ENCODE_FAILED = 1, EXIT_USAGE = 2;

/// The help text, its defaults read from the encoder's own so they are stated once.
std::string help ()
{
    // RTM Encode_30: the encoder's own defaults (with_encoder_defaults), AV1 tiles at quality 80, with the slide's
    // cipher, which EncoderCipher's default model (reference) writes.
    const IrisSlide::EncoderDesc defaults = IrisSlide::with_encoder_defaults({});
    const IrisSlide::EncoderCipher cipher_defaults;
    return std::format(
        "IrisSlideEncoder encodes a whole-slide image as an Iris slide (.iris).\n"
        "  -s, --source PATH        the slide: a DICOM whole-slide instance (JPEG, JPEG 2000 or HTJ2K frames)\n"
        "  -o, --outdir PATH        the folder <source stem>.<encoding>.iris is written to (default: the source's)\n"
        "  -e, --encoding NAME      the tile encoding: jpeg or av1 (default {})\n"
        "  -q, --quality N          tile quality, 1-100 (default {})\n"
        "      --subsampling S      chroma subsampling: 444, 422 or 420 (default {} for jpeg; av1 is 420 alone)\n"
        "      --layer-step N       the scale between written layers, a power of two from 2 (default {})\n"
        "      --effort N           how hard to work on each tile, 0 (fastest) to 6 (slowest, usually smallest); av1 only (default {})\n"
        "      --tier NAME          where one-plane AV1 tiles are made: first (the fastest this build carries that starts),\n"
        "                           parent, vulkan or cpu (default first)\n"
        "      --write-order NAME   the tiles' order in the file: row, the same bytes every run and a row one range of the file,\n"
        "                           or completion, each tile as it is made (default row)\n"
        "      --memory-budget GIB  memory held at once at most, less under memory pressure (default: half of physical memory)\n"
        "  -c, --concurrency N      worker threads (default: every core, {} here)\n"
        "      --model NAME         the slide's model, trained on its own tiles and written in its cipher: reference or none (default reference)\n"
        "      --precision NAME     the reference model's arithmetic: fp16, or uint8 quantized (default fp16)\n"
        "      --codebook N         the codebook's entries, added after the model; 0 for none (default {})\n"
        "      --lambda X           the codebook's rate weight: a cell's entry costs its squared error plus X times its bits (default {})\n"
        "      --samples N          the tiles the model trains on, none held out (default {})\n"
        "      --validate on|off    run the trained model through ONNX Runtime before embedding it (default off; needs a build with IRIS_SLIDE_ONNX_RUNTIME=ON)\n"
        "      --ssim on|off        score the finest layer's SSIM through ONNX Runtime and write it in the log; PSNR is always\n"
        "                           scored (default off; needs a build with IRIS_SLIDE_ONNX_RUNTIME=ON)\n"
        "      --i2s KEY=VALUE      one of the slide's I2S attributes, the scanner's; repeat for each (needs --i2s-version)\n"
        "      --i2s-version M.N    the I2S version the attributes follow, such as 0.1\n"
        "  -h, --help               this text\n",
        IrisSlide::encoding_word(defaults.encoding), defaults.quality,
        IrisSlide::subsampling_name(IrisSlide::default_subsampling(IrisSlide::TILE_ENCODING_JPEG)), defaults.layer_step, int(defaults.effort),
        defaults.concurrency, cipher_defaults.codebook_entries, cipher_defaults.codebook_lambda, cipher_defaults.samples);
}
/// A whole decimal number; throws std::invalid_argument naming @p flag and the text otherwise.
std::uint64_t number_of (std::string_view flag, std::string_view text)
{
    std::uint64_t value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    const bool is_whole = error == std::errc() && end == text.data() + text.size();
    if (!is_whole) throw std::invalid_argument(std::string(flag) + " takes a whole number, given \"" + std::string(text) + "\"");
    return value;
}
/// A positive number of GiB as bytes; the whole text must be the number.
std::uint64_t gib_of (std::string_view text)
{
    const std::string copy(text);
    char* end = nullptr;
    const double gib = std::strtod(copy.c_str(), &end);
    const bool is_positive = end == copy.c_str() + copy.size() && std::isfinite(gib) && gib > 0;
    if (!is_positive) throw std::invalid_argument("memory budget \"" + copy + "\" is not a positive number of GiB");
    // A double past 2^64 converted to uint64 is undefined behavior: the largest budget is refused before it.
    constexpr double MAX_BYTES = 18446744073709549568.0;   // the largest double below 2^64
    const double bytes = gib * BYTES_PER_GIB;
    if (bytes > MAX_BYTES) throw std::invalid_argument("memory budget " + copy + " GiB is above 2^64 bytes");
    return static_cast<std::uint64_t>(bytes);
}
/// The model named on the command line (RTM Encode_22); a caller's own trainer is a C++ caller's.
IrisSlide::EncoderModel model_of (std::string_view name)
{
    if (name == "reference") return IrisSlide::EncoderModel::MODEL_REFERENCE;
    if (name == "none") return IrisSlide::EncoderModel::MODEL_NONE;
    throw std::invalid_argument("model \"" + std::string(name) + "\" is not reference or none");
}
/// An I2S version, MAJOR.MINOR, each 0 to 255, packed as the file stores it: major << 8 | minor
/// (RTM Identity_07).
std::uint16_t i2s_version_of (std::string_view text)
{
    const auto dot = text.find('.');
    std::uint32_t major = 0, minor = 0;
    const bool is_split = dot != std::string_view::npos && dot > 0 && dot + 1 < text.size();
    const auto [major_end, major_error] = std::from_chars(text.data(), text.data() + (is_split ? dot : 0), major);
    const auto [minor_end, minor_error] = std::from_chars(text.data() + (is_split ? dot + 1 : 0), text.data() + text.size(), minor);
    const bool is_version = is_split && major_error == std::errc() && major_end == text.data() + dot && minor_error == std::errc() &&
                            minor_end == text.data() + text.size() && major <= 0xFFU && minor <= 0xFFU;
    if (!is_version) throw std::invalid_argument("--i2s-version takes MAJOR.MINOR, given \"" + std::string(text) + "\"");
    return static_cast<std::uint16_t>(major << 8U | minor);
}
/// A finite number at least 0; the whole text must be the number.
float lambda_of (std::string_view text)
{
    const std::string copy(text);
    char* end = nullptr;
    const double value = std::strtod(copy.c_str(), &end);
    if (end != copy.c_str() + copy.size() || !std::isfinite(value) || value < 0) throw std::invalid_argument("lambda \"" + copy + "\" is not a number at least 0");
    return static_cast<float>(value);
}
int usage (const std::string& why)
{
    std::cerr << "IrisSlideEncoder: " << why << "\n" << help();
    return EXIT_USAGE;
}
int encode_failed (const std::string& why)
{
    std::cerr << "\nIrisSlideEncoder: " << why << "\n";
    return EXIT_ENCODE_FAILED;
}

// RTM Encode_31
/// Where the progress goes: a terminal, and its width in columns, or a pipe or a file.
struct Output {
    bool is_terminal;
    int  columns;
};
/// Standard output as Output, read once: the terminal's width from the console (Windows) or TIOCGWINSZ.
Output output_of_stdout ()
{
#if defined(_WIN32)
    if (_isatty(_fileno(stdout)) == 0) return {false, COLUMNS_UNKNOWN};
    CONSOLE_SCREEN_BUFFER_INFO console {};
    const BOOL has_console = GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &console);
    if (has_console == 0) return {true, COLUMNS_UNKNOWN};
    return {true, console.srWindow.Right - console.srWindow.Left + 1};
#else
    if (isatty(STDOUT_FILENO) == 0) return {false, COLUMNS_UNKNOWN};
    winsize size {};
    const int status = ioctl(STDOUT_FILENO, TIOCGWINSZ, &size);
    if (status != 0 || size.ws_col == 0) return {true, COLUMNS_UNKNOWN};
    return {true, int(size.ws_col)};
#endif
}
/// @p span as minutes and seconds, MM:SS, the minutes growing past 99 when they must.
std::string clock_of (std::chrono::steady_clock::duration span)
{
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(span).count();
    return std::format("{:02}:{:02}", seconds / SECONDS_PER_MINUTE, seconds % SECONDS_PER_MINUTE);
}
/// The progress line, as Iris-Codec's command drew it: a bar, the fraction done, the time elapsed and the time left
/// at the rate so far (--:-- before any tile is written), and the tile bytes held. On a terminal the bar takes half
/// its width, less where the line would otherwise wrap, which would break the redraw in place.
std::string progress_line (const IrisSlide::EncoderProgress& progress, std::chrono::steady_clock::duration elapsed, const Output& output)
{
    const double done = std::clamp(double(progress.fraction), 0.0, 1.0);
    const std::string remaining = done > 0.0
        ? clock_of(std::chrono::duration_cast<std::chrono::steady_clock::duration>(elapsed * ((1.0 - done) / done)))
        : std::string("--:--");
    const std::string text = std::format(" {:5.1f}%  {} elapsed, {} remaining  {} MiB held", done * PERCENT, clock_of(elapsed),
                                         remaining, progress.resident_bytes / BYTES_PER_MIB);
    const int width = output.is_terminal
        ? std::max(BAR_WIDTH_MIN, std::min(output.columns / BAR_SHARE, output.columns - int(text.size()) - BAR_BRACKETS - LAST_COLUMN))
        : PIPE_BAR_WIDTH;
    const int filled = int(done * width);
    std::string line = "[";
    for (int cell = 0; cell < filled; ++cell) line += BAR_FILLED;
    line += std::string(std::size_t(width - filled), '.');
    return line + "]" + text;
}
/// Writes @p line: redrawn over the last on a terminal, padded to its width so a shorter line leaves nothing of a
/// longer one; a line of its own in a pipe or a file.
void print_progress (const std::string& line, const Output& output)
{
    if (!output.is_terminal) {
        std::cout << line << "\n" << std::flush;
        return;
    }
    std::cout << "\r" << line << std::string(std::size_t(std::max(0, output.columns - LAST_COLUMN - int(line.size()))), ' ') << std::flush;
}

/// What the command line asks for: the encode, and the slide's cipher (RTM Encode_22).
struct Request {
    IrisSlide::EncoderDesc   desc;
    IrisSlide::EncoderCipher cipher;
};
/// The arguments as a Request; throws std::invalid_argument naming the one refused.
Request request_of (int argc, char const* argv[])
{
    Request request;
    IrisSlide::EncoderDesc& desc = request.desc;
    IrisSlide::EncoderCipher& cipher = request.cipher;
    std::optional<IrisSlide::Subsampling> subsampling;
    for (int i = 1; i < argc; ++i) {
        const std::string_view flag = argv[i];
        if (i + 1 >= argc) throw std::invalid_argument(std::string(flag) + " needs a value");
        const std::string_view value = argv[++i];
        if (flag == "-s" || flag == "--source") desc.source = std::string(value);
        else if (flag == "-o" || flag == "--outdir") desc.destination = std::string(value);
        else if (flag == "-e" || flag == "--encoding") desc.encoding = IrisSlide::encoding_of(value);
        else if (flag == "--subsampling") subsampling = IrisSlide::subsampling_of(value);
        else if (flag == "--memory-budget") desc.memory_budget = gib_of(value);
        else if (flag == "-q" || flag == "--quality")
            desc.quality = IrisSlide::narrowed<IrisSlide::Quality>(number_of(flag, value), "quality");
        else if (flag == "--effort")   // RTM Encode_16
            desc.effort = IrisSlide::narrowed<IrisSlide::Effort>(number_of(flag, value), "effort");
        else if (flag == "--write-order") desc.write_order = IrisSlide::write_order_of(value);   // RTM Encode_12 (CompletionOrder_47.24)
        else if (flag == "--tier") desc.tier = IrisSlide::tier_of(value);   // RTM Encode_35 (EncodeTiers_47.11)
        else if (flag == "--layer-step")
            desc.layer_step = IrisSlide::narrowed<std::uint32_t>(number_of(flag, value), "layer step");
        else if (flag == "-c" || flag == "--concurrency")
            desc.concurrency = IrisSlide::narrowed<std::uint32_t>(number_of(flag, value), "concurrency");
        else if (flag == "--model") cipher.model = model_of(value);   // RTM Encode_22
        else if (flag == "--precision") cipher.precision = IrisSlide::precision_of(value);   // RTM Encode_20
        else if (flag == "--codebook")
            cipher.codebook_entries = IrisSlide::narrowed<std::uint32_t>(number_of(flag, value), "codebook entries");
        else if (flag == "--lambda") cipher.codebook_lambda = lambda_of(value);
        else if (flag == "--validate") {   // RTM Encode_24
            if (value != "on" && value != "off") throw std::invalid_argument("validate \"" + std::string(value) + "\" is not on or off");
            cipher.validate = value == "on";
        }
        else if (flag == "--ssim") {   // RTM Encode_25 (ScoreOnce_45.5)
            if (value != "on" && value != "off") throw std::invalid_argument("ssim \"" + std::string(value) + "\" is not on or off");
            cipher.log_ssim = value == "on";
        }
        else if (flag == "--samples")
            cipher.samples = IrisSlide::narrowed<std::uint32_t>(number_of(flag, value), "samples");
        else if (flag == "--i2s") {   // RTM Identity_07: the scanner's attributes, as the Python binding takes them
            const auto equals = value.find('=');
            if (equals == std::string_view::npos || equals == 0)
                throw std::invalid_argument("--i2s takes KEY=VALUE, given \"" + std::string(value) + "\"");
            desc.attributes.type = IrisSlide::METADATA_I2S;
            desc.attributes[std::string(value.substr(0, equals))] = std::u8string(value.begin() + equals + 1, value.end());
        }
        else if (flag == "--i2s-version") desc.attributes.version = i2s_version_of(value);
        else throw std::invalid_argument("unknown argument \"" + std::string(flag) + "\"");
    }
    desc.subsampling = subsampling;   // empty unless named: the encoder takes the encoding's own
    if (!desc.attributes.empty() && desc.attributes.version == 0) throw std::invalid_argument("--i2s needs --i2s-version");
    if (desc.source.empty()) throw std::invalid_argument("a source slide is needed (-s)");
    if (desc.destination.empty()) desc.destination = desc.source.has_parent_path() ? desc.source.parent_path() : ".";
    return request;
}

int encode (const Request& request)
{
    IrisSlide::Encoder encoder;
    const auto created = IrisSlide::create_encoder(request.desc, request.cipher, encoder);
    if (created.failed()) return encode_failed(created.message);
    const auto dispatched = IrisSlide::dispatch_encoder(encoder);
    if (dispatched.failed()) return encode_failed(dispatched.message);

    // RTM Encode_31: what is encoded, its progress with the time elapsed and left, and the time the whole encode took.
    const Output output = output_of_stdout();
    const auto interval = output.is_terminal ? std::chrono::steady_clock::duration(TERMINAL_INTERVAL)
                                             : std::chrono::steady_clock::duration(PIPE_INTERVAL);
    const auto started = std::chrono::steady_clock::now();
    IrisSlide::EncoderProgress progress;
    const auto first = IrisSlide::encoder_progress(encoder, progress);
    if (first.failed()) return encode_failed(first.message);
    std::cout << "Encoding " << request.desc.source.string() << " to " << progress.file.string() << "\n" << std::flush;
    auto next_line = started;   // when the next progress line is due, the first at once
    while (progress.state == IrisSlide::EncoderState::ACTIVE) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= next_line) {
            print_progress(progress_line(progress, now - started, output), output);
            next_line = now + interval;
        }
        std::this_thread::sleep_for(POLL_INTERVAL);
        const auto read = IrisSlide::encoder_progress(encoder, progress);
        if (read.failed()) return encode_failed(read.message);
    }
    const auto took = std::chrono::steady_clock::now() - started;
    if (output.is_terminal) std::cout << "\n";   // the redrawn line ends before anything else is written
    if (progress.state != IrisSlide::EncoderState::DONE) return encode_failed("the encode did not complete: " + progress.error);
    std::cout << std::format("Wrote {} in {} ({:.1f} s), at most {} MiB held\n", progress.file.string(), clock_of(took),
                             std::chrono::duration<double>(took).count(), progress.peak_resident_bytes / BYTES_PER_MIB);
    return EXIT_DONE;
}
} // namespace

int main (int argc, char const* argv[])
{
    // The command line's boundary: every exception becomes a message and a non-zero exit.
    try {
        for (int i = 1; i < argc; ++i) {
            const std::string_view flag = argv[i];
            if (flag == "-h" || flag == "--help") { std::cout << help(); return EXIT_DONE; }
        }
        Request request;
        try {
            request = request_of(argc, argv);
        } catch (const std::invalid_argument& refused) {
            return usage(refused.what());
        }
        return encode(request);
    } catch (const std::exception& error) {
        return encode_failed(error.what());
    } catch (...) {
        return encode_failed("an unknown exception reached main");
    }
}
