// Copyright (c) 2026 Aptix Bio
//
/**
 * @file ClinicalMain.cpp
 * @brief IrisSlideClinical: a clinical stream appended to an Iris slide, in place, from the command line.
 *
 * RTM Identity_04
 *
 * ClinicalStreamAppend_6.9 (decided 2026-11-30): the stream is the caller's file, written byte for
 * byte (Q6); this file only parses arguments. See IrisSlideClinical.hpp.
 *
 * The Iris Slide Encoder is licensed under the MIT software license.
 */
#include <exception>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>

#include "IrisSlideClinical.hpp"

namespace {
// Exit codes, as the encoder's: 0 done, 1 the append failed, 2 the arguments were wrong.
constexpr int EXIT_DONE = 0, EXIT_APPEND_FAILED = 1, EXIT_USAGE = 2;

constexpr std::string_view HELP =
    "IrisSlideClinical appends a clinical stream to an Iris slide (.iris), in place; copy it first to keep it unchanged.\n"
    "  -s, --slide PATH      the slide, written in place\n"
    "  -c, --clinical PATH   the stream, written byte for byte\n"
    "  -e, --encoding NAME   the stream's serialization: fhir-json, hl7-v2 or fastfhir (default fhir-json)\n"
    "  -h, --help            this text\n";

using Iris::File::constants::ClinicalEncodings;

ClinicalEncodings encoding_of(std::string_view name)
{
    if (name == "fhir-json") return ClinicalEncodings::CLINICAL_FHIR_JSON;
    if (name == "hl7-v2") return ClinicalEncodings::CLINICAL_HL7_V2;
    if (name == "fastfhir") return ClinicalEncodings::CLINICAL_FASTFHIR;
    throw std::invalid_argument("encoding \"" + std::string(name) + "\" is not fhir-json, hl7-v2 or fastfhir");
}

IrisSlide::ClinicalAppendDesc desc_of(int argc, char const* argv[])
{
    IrisSlide::ClinicalAppendDesc desc {.encoding = ClinicalEncodings::CLINICAL_FHIR_JSON};
    std::filesystem::path clinical;
    for (int i = 1; i < argc; ++i) {
        const std::string_view flag = argv[i];
        if (i + 1 >= argc) throw std::invalid_argument(std::string(flag) + " needs a value");
        const std::string_view value = argv[++i];
        if (flag == "-s" || flag == "--slide") desc.slide = std::string(value);
        else if (flag == "-c" || flag == "--clinical") clinical = std::string(value);
        else if (flag == "-e" || flag == "--encoding") desc.encoding = encoding_of(value);
        else throw std::invalid_argument("unknown argument \"" + std::string(flag) + "\"");
    }
    if (desc.slide.empty()) throw std::invalid_argument("a slide is needed (-s)");
    if (clinical.empty()) throw std::invalid_argument("a clinical stream is needed (-c)");
    std::ifstream stream(clinical, std::ios::binary);
    if (!stream) throw std::invalid_argument(clinical.string() + " could not be read");
    desc.stream.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
    return desc;
}
}  // namespace

int main(int argc, char const* argv[])
{
    // The command line's boundary: every exception becomes a message and a non-zero exit.
    try {
        for (int i = 1; i < argc; ++i)
            if (std::string_view(argv[i]) == "-h" || std::string_view(argv[i]) == "--help") { std::cout << HELP; return EXIT_DONE; }
        IrisSlide::ClinicalAppendDesc desc;
        try {
            desc = desc_of(argc, argv);
        } catch (const std::invalid_argument& refused) {
            std::cerr << "IrisSlideClinical: " << refused.what() << "\n" << HELP;
            return EXIT_USAGE;
        }
        IrisSlide::append_clinical_stream(desc);
        std::cout << "Appended the clinical stream to " << desc.slide.string() << "\n";
        return EXIT_DONE;
    } catch (const std::exception& error) {
        std::cerr << "IrisSlideClinical: " << error.what() << "\n";
        return EXIT_APPEND_FAILED;
    } catch (...) {
        std::cerr << "IrisSlideClinical: an unknown exception reached main\n";
        return EXIT_APPEND_FAILED;
    }
}
