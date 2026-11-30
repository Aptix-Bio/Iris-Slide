/**
 * @file IrisSlideClinical.cpp
 * @brief A clinical stream appended to a slide already written (ClinicalStreamAppend_6.9).
 *
 * RTM Identity_04
 *
 * The Iris Slide Encoder is licensed under the MIT software license.
 */
#include "IrisSlideClinical.hpp"

#include <cstdint>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <system_error>
#include <vector>

#include "IrisFileExtension.hpp"

namespace IrisSlide {
namespace {
namespace File   = Iris::File;
namespace blocks = Iris::File::blocks;
using HeaderBlock   = blocks::FILE_HEADER;
using MetadataBlock = blocks::METADATA;
using ClinicalBlock = blocks::CLINICAL_METADATA;

/// IFE 1.1, the first version whose METADATA holds CLINICAL_OFFSET, as major << 16 | minor.
constexpr std::uint32_t FIRST_CLINICAL_VERSION = 0x00010001u;

/// What the slide's file header records, read from its mapping.
struct HeaderFields {
    std::uint64_t file_size = 0;
    std::uint32_t version   = 0;   // major << 16 | minor
    std::uint32_t revision  = 0;
    File::Offset  metadata  = File::constants::NULL_OFFSET;
};

/// @p path mapped, its structure validated and lifted; throws naming the path and IFE's message.
File::Parser parsed(const std::filesystem::path& path, const File::Abstraction::File*& file)
{
    File::Parser parser;
    const Iris::Result mapped = File::create_parser({.filepath = path}, parser);
    if (mapped.failed()) throw std::invalid_argument(path.string() + " could not be read: " + mapped.message);
    const Iris::Result valid = parser.validate_file_structure();
    if (valid.failed()) throw std::invalid_argument(path.string() + " is not a valid Iris slide: " + valid.message);
    const Iris::Result lifted = parser.abstraction(file);
    if (lifted.failed()) throw std::invalid_argument(path.string() + " could not be read: " + lifted.message);
    return parser;
}

HeaderFields header_of(const File::Parser& parser)
{
    const File::BYTE* base = parser.data();
    return {
        .file_size = File::load<std::uint64_t>(base + HeaderBlock::offset::FILE_SIZE),
        .version   = std::uint32_t{File::load<std::uint16_t>(base + HeaderBlock::offset::EXTENSION_MAJOR)} << 16 |
                     File::load<std::uint16_t>(base + HeaderBlock::offset::EXTENSION_MINOR),
        .revision  = File::load<std::uint32_t>(base + HeaderBlock::offset::FILE_REVISION),
        .metadata  = File::load<std::uint64_t>(base + HeaderBlock::offset::METADATA_OFFSET),
    };
}

/// The CLINICAL_METADATA block for @p desc at @p offset, as IFE's block tier writes it.
std::vector<File::BYTE> clinical_block(const ClinicalAppendDesc& desc, File::Offset offset)
{
    const blocks::ClinicalMetadataCreateInfo info {
        .ENCODING = static_cast<File::constants::ClinicalEncodings>(desc.encoding),
        .bytes    = reinterpret_cast<const File::BYTE*>(desc.stream.data()),
        .count    = desc.stream.size()};
    std::vector<File::BYTE> block(blocks::size_of(info));
    // The block tier writes at base + offset; written at 0 into this buffer, its self-reference
    // then becomes the offset the block takes in the file.
    const blocks::Status status = blocks::store(block.data(), 0, info);
    if (!status) throw std::runtime_error("the clinical stream's block failed to store (field '" + std::string(status.field) + "')");
    File::store<std::uint64_t>(block.data() + ClinicalBlock::offset::VALIDATION, offset);
    return block;
}

template <typename T>
void write_at(std::fstream& file, std::uint64_t offset, T value)
{
    File::BYTE bytes[sizeof(T)];
    File::store<T>(bytes, value);
    file.seekp(static_cast<std::streamoff>(offset));
    file.write(reinterpret_cast<const char*>(bytes), sizeof(T));
}

/// The slide's header and METADATA put back as they were, and its appended bytes cut off, unless
/// released: a failed append leaves the slide as it found it.
struct Rollback {
    std::filesystem::path path;
    HeaderFields header;
    bool kept = false;
    ~Rollback()
    {
        if (kept) return;
        try {
            std::fstream slide(path, std::ios::in | std::ios::out | std::ios::binary);
            write_at<std::uint64_t>(slide, header.metadata + MetadataBlock::offset::CLINICAL_OFFSET, File::constants::NULL_OFFSET);
            write_at<std::uint64_t>(slide, HeaderBlock::offset::FILE_SIZE, header.file_size);
            write_at<std::uint32_t>(slide, HeaderBlock::offset::FILE_REVISION, header.revision);
            slide.close();
            std::error_code ignored;
            std::filesystem::resize_file(path, header.file_size, ignored);
        } catch (...) {
            // Nothing more can be done in a destructor; the append's own exception names the failure.
        }
    }
};
}  // namespace

void append_clinical_stream(const ClinicalAppendDesc& desc)
{
    // The checks that need nothing read, then the slide's own, all before a byte is written.
    if (desc.stream.empty()) throw std::invalid_argument("the clinical stream is empty");
    if (desc.stream.size() > std::numeric_limits<std::uint32_t>::max())
        throw std::invalid_argument("a " + std::to_string(desc.stream.size()) + "-byte clinical stream is past CLINICAL_METADATA's 32-bit COUNT");
    const auto encoding = static_cast<File::constants::ClinicalEncodings>(desc.encoding);
    if (desc.encoding == Iris::CLINICAL_UNDEFINED || File::constants::member_name(encoding).empty())
        throw std::invalid_argument("clinical encoding " + std::to_string(int(desc.encoding)) + " names no serialization IFE defines");

    HeaderFields header;
    {
        // The mapping is released at the end of this scope, before the slide is written.
        const File::Abstraction::File* file = nullptr;
        const File::Parser parser = parsed(desc.slide, file);
        if (file->clinicalOffset != File::constants::NULL_OFFSET)
            throw std::invalid_argument(desc.slide.string() + " already carries a clinical stream, at offset " +
                                        std::to_string(file->clinicalOffset) + "; a slide has one");
        header = header_of(parser);
        if (header.version < FIRST_CLINICAL_VERSION)
            throw std::invalid_argument(desc.slide.string() + " is IFE " + std::to_string(header.version >> 16) + "." +
                                        std::to_string(header.version & 0xFFFFu) + ", whose METADATA has no CLINICAL_OFFSET");
        if (header.file_size != parser.size())
            throw std::invalid_argument(desc.slide.string() + " records " + std::to_string(header.file_size) +
                                        " bytes in FILE_SIZE and holds " + std::to_string(parser.size()));
    }

    const File::Offset at = header.file_size;   // the stream goes at the slide's end
    const std::vector<File::BYTE> block = clinical_block(desc, at);
    Rollback rollback {.path = desc.slide, .header = header};
    {
        std::fstream slide(desc.slide, std::ios::in | std::ios::out | std::ios::binary);
        if (!slide) throw std::runtime_error(desc.slide.string() + " could not be opened to write");
        // The block, then the sizes, then METADATA's pointer to it, the write that makes it the
        // slide's: until then a reader finds no clinical stream.
        slide.seekp(static_cast<std::streamoff>(at));
        slide.write(reinterpret_cast<const char*>(block.data()), static_cast<std::streamsize>(block.size()));
        write_at<std::uint64_t>(slide, HeaderBlock::offset::FILE_SIZE, at + block.size());
        write_at<std::uint32_t>(slide, HeaderBlock::offset::FILE_REVISION, header.revision + 1);
        write_at<std::uint64_t>(slide, header.metadata + MetadataBlock::offset::CLINICAL_OFFSET, at);
        slide.flush();
        if (!slide) throw std::runtime_error(desc.slide.string() + " could not be written");
    }

    // The slide as a reader finds it: valid, its clinical stream where it was written.
    const File::Abstraction::File* file = nullptr;
    const File::Parser parser = parsed(desc.slide, file);
    if (file->clinicalOffset != at + ClinicalBlock::header_size || file->clinicalSize != desc.stream.size())
        throw std::runtime_error(desc.slide.string() + " does not read back the clinical stream written");
    rollback.kept = true;
}

}  // namespace IrisSlide
