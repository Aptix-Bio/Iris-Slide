// Copyright (c) 2026 Aptix Bio
//
/**
 * @file CipherMain.cpp
 * @brief IrisSlideCipher: a slide's codec cipher appended to it, in place, from the command line.
 *
 * RTM Encode_18
 *
 * CipherStreamWriter_32.8 (decided 2026-12-02): the ONNX model, and the codebook and tiles' VQ
 * indices of a version-2 index file, appended to an encoded slide as its CIPHER run. The model and
 * the indices serve the layer the index file names, or the highest-resolution layer with a model
 * alone. This file only parses arguments. See IrisSlideCipherAppend.hpp and IrisSlideIndexFile.hpp.
 *
 * The Iris Slide Encoder is licensed under the MIT software license.
 */
#include <charconv>
#include <exception>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "IrisCore.hpp"
#include "IrisSlideCipherAppend.hpp"
#include "IrisSlideIndexFile.hpp"
#include "IrisSlideRans.hpp"
#include "IrisSlideCore.hpp"
#include "IrisSlideTiles.hpp"

namespace {
// Exit codes, as the encoder's: 0 done, 1 the append failed, 2 the arguments were wrong.
constexpr int EXIT_DONE = 0, EXIT_APPEND_FAILED = 1, EXIT_USAGE = 2;

constexpr std::string_view HELP =
    "IrisSlideCipher appends a codec cipher to an Iris slide (.iris), in place; copy it first to keep it unchanged.\n"
    "  -s, --slide PATH      the slide, written in place\n"
    "  -m, --model PATH      the ONNX model (MODEL_CONTRACT_RGB_CORRECTIONS)\n"
    "  -i, --indices PATH    a version-2 index file: the codebook and each tile's VQ indices (optional)\n"
    "  -l, --lanes N         the rANS lanes each tile's indices are coded in, 1 to 255 (default 4)\n"
    "  -h, --help            this text\n";

struct Arguments {
    std::filesystem::path slide, model, indices;
    std::uint8_t lanes = IrisSlide::CIPHER_LANES_DEFAULT;
};

std::uint8_t lanes_of(std::string_view value)
{
    unsigned lanes = 0;
    const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), lanes);
    if (error != std::errc{} || end != value.data() + value.size() || lanes == 0 || lanes > IrisSlide::RANS_LANES_MAX)
        throw std::invalid_argument("lanes \"" + std::string(value) + "\" is not 1 to " + std::to_string(IrisSlide::RANS_LANES_MAX));
    return static_cast<std::uint8_t>(lanes);
}

Arguments arguments_of(int argc, char const* argv[])
{
    Arguments args;
    for (int i = 1; i < argc; ++i) {
        const std::string_view flag = argv[i];
        if (i + 1 >= argc) throw std::invalid_argument(std::string(flag) + " needs a value");
        const std::string_view value = argv[++i];
        if (flag == "-s" || flag == "--slide") args.slide = std::string(value);
        else if (flag == "-m" || flag == "--model") args.model = std::string(value);
        else if (flag == "-i" || flag == "--indices") args.indices = std::string(value);
        else if (flag == "-l" || flag == "--lanes") args.lanes = lanes_of(value);
        else throw std::invalid_argument("unknown argument \"" + std::string(flag) + "\"");
    }
    if (args.slide.empty()) throw std::invalid_argument("a slide is needed (-s)");
    if (args.model.empty()) throw std::invalid_argument("a model is needed (-m)");
    return args;
}

std::vector<std::uint8_t> read_bytes(const std::filesystem::path& path)
{
    std::ifstream stream(path, std::ios::binary);
    if (!stream) throw std::invalid_argument(path.string() + " could not be read");
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

int append(const Arguments& args)
{
    using namespace Iris::File::constants;
    std::uint32_t layers = 0;
    IrisSlide::IndexFile index;
    {
        Iris::File::Parser parser;
        const Iris::File::Abstraction::File* file = nullptr;
        if (const Iris::Result r = Iris::File::create_parser({.filepath = args.slide}, parser); r.failed())
            throw std::invalid_argument(args.slide.string() + " could not be read: " + r.message);
        if (const Iris::Result r = parser.abstraction(file); r.failed())
            throw std::invalid_argument(args.slide.string() + " could not be read: " + r.message);
        layers = static_cast<std::uint32_t>(file->tileTable.extent.layers.size());
        if (!args.indices.empty()) index = IrisSlide::read_index_file(args.indices, *file);
    }
    const std::vector<std::uint8_t> model = read_bytes(args.model);
    std::vector<std::span<const std::uint16_t>> tiles(index.tiles.begin(), index.tiles.end());
    IrisSlide::CipherAppendDesc desc {
        .slide = args.slide,
        .layers = {.start = args.indices.empty() ? layers - 1 : index.layer, .number = 1},
        .model = {.contract = ModelContracts::MODEL_CONTRACT_RGB_CORRECTIONS,
                  .serialized = Iris::Wrap_weak_buffer_fom_data(model.data(), model.size())},
        .tile_indices = tiles,
        .lanes = args.lanes};
    if (!args.indices.empty())
        desc.codebook = {.role = CodebookRoles::CODEBOOK_ROLE_ADDED_AFTER_MODEL, .entries = index.entries, .values = index.values,
                         .dtype = index.dtype, .multiplier = index.multiplier,
                         .stored = Iris::Wrap_weak_buffer_fom_data(index.codebook.data(), index.codebook.size())};
    IrisSlide::CipherAppendInfo info;
    if (const Iris::Result appended = IrisSlide::append_cipher(desc, info); appended.failed()) throw std::runtime_error(appended.message);
    std::cout << "Appended the cipher to " << args.slide.string() << " at byte " << info.at << ": " << info.total
              << " bytes, the run " << info.run_size << ", " << info.stored_tiles << " tiles' index streams at "
              << static_cast<unsigned>(info.precision) << "-bit precision\n";
    return EXIT_DONE;
}
}  // namespace

int main(int argc, char const* argv[])
{
    // The command line's boundary: every exception becomes a message and a non-zero exit.
    try {
        for (int i = 1; i < argc; ++i)
            if (std::string_view(argv[i]) == "-h" || std::string_view(argv[i]) == "--help") { std::cout << HELP; return EXIT_DONE; }
        Arguments args;
        try {
            args = arguments_of(argc, argv);
        } catch (const std::exception& refused) {
            std::cerr << "IrisSlideCipher: " << refused.what() << "\n" << HELP;
            return EXIT_USAGE;
        }
        return append(args);
    } catch (const std::exception& error) {
        std::cerr << "IrisSlideCipher: " << error.what() << "\n";
        return EXIT_APPEND_FAILED;
    } catch (...) {
        std::cerr << "IrisSlideCipher: an unknown exception reached main\n";
        return EXIT_APPEND_FAILED;
    }
}
