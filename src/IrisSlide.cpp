//
//  IrisSlide.cpp
//  Iris
//
//  Created by Ryan Landvater on 1/9/24.
//
#include <assert.h>
#include <concepts>
#include "IrisSlidePriv.hpp"
#include "IrisSlideCipher.hpp"
#include "IrisSlidePhantomPriv.hpp"

namespace IrisSlide {
Iris::Result is_iris_slide_file(const std::string &file_path) noexcept
{
    try {
        // RTM Api_06: IFE's own domain and code are kept; the message gains the path.
        Iris::File::Parser parser;
        Iris::Result result = Iris::File::create_parser({.filepath = file_path}, parser);
        if (result.succeeded())
            result = parser.is_iris_slide_file();
        if (result.failed())
            result.message = "Iris File Extension test failed (" + file_path + "): " + result.message;
        return result;
    } catch (const std::exception&e) {
        return codec_failure(SlideError::FILE_NOT_OPENED, "Iris File Extension test failed ("+
            file_path + "): " +
            e.what() + "\n");
    }
}
Iris::Result validate_slide (const struct SlideOpenInfo &info) noexcept
{
    try {
        // RTM Api_06: a path IFE cannot map returns IFE's own Result.
        Iris::File::Parser parser;
        const Iris::Result opened = Iris::File::create_parser({.filepath = info.filePath}, parser);
        return opened.failed() ? opened : parser.validate_file_structure();
    } catch (const std::exception &e) {
        return codec_failure(SlideError::FILE_NOT_OPENED, "Iris File Extension slide (" + 
            info.filePath + ") failed validation: " +
            e.what () + "\n");
    }
}
Slide open_slide (const struct SlideOpenInfo &info) noexcept
{
    try {
        // Create a context if not provided
        Context context = info.context;
        if (context == nullptr) {
            ContextCreateInfo context_info {};
            context = std::make_shared<Context_t>(context_info);
        }
        if (context == nullptr) 
            throw std::runtime_error("No valid context");
        
        // The Parser maps the file read-only and owns the mapping for as long
        // as the slide holds it.
        Iris::File::Parser parser;
        throw_if_failed(Iris::File::create_parser({.filepath = info.filePath}, parser));
        return std::make_shared<Slide_t>(context, parser);
        
    } catch (const std::exception &e) {
        std::cerr   << "Failed to open the slide "
                    << info.filePath << ": "
                    << e.what() << "\n";
        return nullptr;
    }
}
Iris::Result get_slide_info(const Slide &slide, SlideInfo& info) noexcept
{
    try {
        if (!slide)
            throw std::runtime_error("no valid slide object");
        
        info = slide->get_slide_info();
        
        return Iris::Result::success();
    } catch (const std::exception& e) {
        return codec_failure(SlideError::SLIDE_INFO_UNREADABLE, std::string("Failed to read slide info: ") + e.what());
    }
}
// RTM Api_10
Iris::Result get_clinical_stream(const Slide& slide, ClinicalStreamInfo& info) noexcept
{
    // Preconditions: none on the caller; a null slide is refused. @p info is written only on success.
    using Iris::File::constants::ClinicalEncodings;
    const auto unreadable = [](const std::string& why) {
        return codec_failure(SlideError::SLIDE_INFO_UNREADABLE, "the slide's clinical stream was not read: " + why);
    };
    try {
        if (!slide) return unreadable("no slide was given");
        // IFE lifts the stream's range and encoding without copying the stream (IFE's
        // Abstraction::File::clinicalOffset), so the bytes are handed out in place in the mapping.
        const Iris::File::Abstraction::File& file = slide->abstraction();
        if (file.clinicalOffset == Iris::File::constants::NULL_OFFSET) {
            info = ClinicalStreamInfo {};
            return Iris::Result::success();
        }
        // IFE refuses at open a slide whose stream runs past the file, so the range lies in the mapping.
        const auto encoding = static_cast<ClinicalEncodings>(file.clinicalEncoding);
        if (encoding == ClinicalEncodings::CLINICAL_UNDEFINED || Iris::File::constants::member_name(encoding).empty())
            return unreadable("clinical encoding " + std::to_string(file.clinicalEncoding) + " names no serialization IFE defines");
        info = ClinicalStreamInfo {
            .encoding = encoding,
            .stream   = Iris::Wrap_weak_buffer_fom_data(slide->get_slide_parser().data() + file.clinicalOffset, file.clinicalSize),
        };
        return Iris::Result::success();
    } catch (const std::exception& e) {
        return unreadable(e.what());
    } catch (...) {
        return unreadable("an unknown exception in get_clinical_stream");
    }
}
Buffer read_slide_tile(const SlideTileReadInfo &info) noexcept
{
    try {
        // Ensure the slide object is valid
        if (info.slide == NULL)
            throw std::runtime_error("No valid codec slide object");
        
        // Read the slide tile
        auto result = info.slide->read_slide_tile(info);
        return result;
        
    } catch (const std::exception& e) {
        std::cerr << "Failed to read the slide tile"
                    << "[layer " << info.layerIndex
                    << ", tile " << info.tileIndex
                    << "]: " << e.what() << "\n";
        return NULL;
    }   return NULL;
}
// RTM Api_04
/// The tile reads' boundary: @p read's failure as a Result, IFE's own kept (ARCHITECTURE D12), any
/// other as TILE_UNREADABLE naming the tile.
template <std::invocable<const Slide_t&> Read>
static Result tile_boundary(const TileReadDesc& desc, Read&& read) noexcept
{
    const auto unreadable = [&desc](const std::string& why) {
        return codec_failure(SlideError::TILE_UNREADABLE, "layer " + std::to_string(desc.layer) + ", tile " +
                             std::to_string(desc.tile) + " was not read: " + why);
    };
    try {
        if (!desc.slide) return unreadable("no slide was given");
        read(*desc.slide);
        return Iris::Result::success();
    } catch (const ResultFailure& failure) {
        return failure.result();
    } catch (const std::exception& e) {
        return unreadable(e.what());
    } catch (...) {
        return unreadable("an exception of an unknown type");
    }
}
/// What a read of @p desc writes: the slide's info, and the form it returns, the corrected tile where
/// the slide's cipher applies to an encoded tile (RTM Api_08; ReadTileCorrected_37.3).
static TileReadInfo read_info(const Slide_t& slide, const TileReadDesc& desc)
{
    TileReadInfo info = slide.tile_read_info(desc);
    info.correction = info.z_planes != 0 ? read_correction(slide, desc) : TileCorrection::DECODED;
    return info;
}
Result get_tile_read_info(const TileReadDesc& desc, TileReadInfo& info) noexcept
{
    return tile_boundary(desc, [&desc, &info](const Slide_t& slide) { info = read_info(slide, desc); });
}
Result read_tile(const TileReadDesc& desc, Buffer& pixels, TileReadInfo& info) noexcept
{
    return tile_boundary(desc, [&desc, &pixels, &info](const Slide_t& slide) {
        info = read_info(slide, desc);
        slide.read_tile(desc, info, pixels);
        if (info.correction == TileCorrection::CIPHER) correct_tile(slide, desc, info, pixels);
    });
}
// RTM Api_07
Result get_tile(const TileReadDesc& desc, TileGetInfo& info) noexcept
{
    // Assigned only once the slide's call returns, so a failure leaves @p info unchanged.
    return tile_boundary(desc, [&desc, &info](const Slide_t& slide) { info = slide.get_tile(desc); });
}
Result get_associated_image_info(const Slide &slide, AssociatedImageInfo &info) noexcept
{
    try {
        if (!slide) throw std::runtime_error
            ("No valid codec slide object");
        if (!info.imageLabel.size()) throw std::runtime_error
            ("No image label provided within AssociatedImageInfo struct");
        
        info = slide->get_assoc_image_info(info.imageLabel);
        return Iris::Result::success();
        
    } catch (const std::exception& e) {
        return codec_failure(SlideError::ASSOCIATED_IMAGE_UNREADABLE, std::string("Failed to get associated image info: ") +
            e.what());
    }
}
Buffer read_associated_image(const AssociatedImageReadInfo &info) noexcept
{
    try {
        if (!info.slide) throw std::runtime_error
            ("No valid slide object");
        if (!info.imageLabel.size()) throw std::runtime_error
            ("No image label provided within AssociatedImageReadInfo struct");
        
        return info.slide->read_assc_image(info);
        
    } catch (const std::exception& error) {
        std::cerr   << "Failed to read the associated image labeled \""
                    << info.imageLabel <<  "\": " << error.what();
        return NULL;
    }   return NULL;
}
Iris::Result annotate_slide(const Annotation &annotation) noexcept
{
    try {
        if (annotation.slide == NULL)
            throw std::runtime_error("No valid codec slide object");
        
        assert(false && "IrisSlide::annotate_slide() in IrisSlide.cpp not yet fully written");
//        return annotation.slide->write_slide_annotation(annotation);
    } catch (std::runtime_error& e) {
        return codec_failure(SlideError::ANNOTATION_NOT_WRITTEN, std::string("Failed to annotate the codec slide: ") +
            e.what());
    }   return codec_failure(SlideError::ANNOTATION_WRITE_UNSUPPORTED, "annotate_slide is not yet implemented");
}
Iris::Result get_slide_annotations(const Slide &slide, Annotations &annotations) noexcept
{
    try {
        if (slide == NULL)
            throw std::runtime_error("No valid codec slide object");
        
        assert(false && "IrisSlide::get_slide_annotations() in IrisSlide.cpp not yet fully written");
        annotations.clear();
        
        return Iris::Result::success();
    } catch (std::runtime_error& e) {
        return codec_failure(SlideError::ANNOTATIONS_UNREADABLE, std::string("Failed to retrieve slide annotation objects: ") +
            e.what());
    }
}
Slide_t::Slide_t    (const Context& cxt, const Iris::File::Parser& parser, Phantom_t* phantom) :
_context                                (cxt),
_parser                                 (parser),
_phantom                                (phantom)
{
    // RTM Api_06: lift now, so a structurally damaged file is refused when it
    // is opened rather than on its first read.
    throw_if_failed(_parser.abstraction(_abstraction));
    // RTM Api_08: never throws; a cipher that cannot be read is held as its refusal.
    _cipher = read_slide_cipher(_parser, *_abstraction);
}
Version Slide_t::get_slide_codec_version() const
{
    return _abstraction->metadata.codec;
}
SlideInfo Slide_t::get_slide_info() const
{
    const auto& file = *_abstraction;
    return SlideInfo {
        .format         = file.tileTable.format,
        .encoding       = file.tileTable.encoding,
        .extent         = file.tileTable.extent,
        .metadata       = file.metadata,
    };
}
const Iris::File::Parser& Slide_t::get_slide_parser() const
{
    return _parser;
}
const Iris::File::Abstraction::File& Slide_t::abstraction() const
{
    return *_abstraction;
}
const SlideCipher& Slide_t::cipher() const
{
    return _cipher;
}
Phantom_t* Slide_t::phantom() const
{
    return _phantom;
}
// RTM Api_07
TileGetInfo Slide_t::get_tile(const TileReadDesc& desc) const
{
    // The tile's own checks, as read_tile makes them: the info of the default pixel layout and the
    // shown plane, which every tile accepts, since nothing here is decoded (D30). The desc carries no
    // Slide, which tile_read_info does not read, so the read path copies no shared pointer.
    const TileReadInfo read = tile_read_info({.layer = desc.layer, .tile = desc.tile});
    // In the parser's mapping or the phantom's arena, which this slide holds open; none for a tile
    // the info calls not resident, so a request landing between the two reads cannot pair them.
    const std::span<const Iris::BYTE> stream = read.resident ? tile_stream(desc, read.global_index) : std::span<const Iris::BYTE> {};
    return {
        .stream         = stream.empty() ? nullptr : Iris::Wrap_weak_buffer_fom_data(stream.data(), stream.size()),
        .length         = read.length,
        .bytes          = stream.size(),
        .encoding       = read.encoding,
        .z_planes       = read.z_planes,
        .scale          = read.scale,
        .global_index   = read.global_index,
        .resident       = read.resident,
    };
}
// RTM Api_07, Phantom_06
std::span<const Iris::BYTE> Slide_t::tile_stream(const TileReadDesc& desc, std::uint64_t global_index) const
{
    if (_phantom) return _phantom->tile(global_index).stream;
    std::span<const Iris::BYTE> bytes;
    throw_if_failed(_parser.tile(desc.layer, desc.tile, bytes));
    return bytes;
}
// RTM Api_04, Decode_08
TileReadInfo Slide_t::tile_read_info(const TileReadDesc& desc) const
{
    const auto& table = _abstraction->tileTable;
    if (table.tileLength > TILE_LENGTH_MAX) throw std::runtime_error
        ("the file's tile length is " + std::to_string(table.tileLength) + " pixels; at most " +
         std::to_string(TILE_LENGTH_MAX) + " is read");
    uint16_t planes = 0;   // refuses a layer or tile the slide does not have, as IFE's own failure
    throw_if_failed(_parser.tile_planes(desc.layer, desc.tile, planes));
    uint64_t global_index = desc.tile;   // IFE's global tile indexing: the tiles of every layer before this one
    for (uint32_t layer = 0; layer < desc.layer; ++layer)
        global_index += uint64_t(table.extent.layers[layer].xTiles) * table.extent.layers[layer].yTiles;
    // RTM Phantom_06: a phantom's tile is its own, landed or not; one not landed has nothing to read
    // yet, as a tile not encoded has nothing, and is queued for fetching.
    bool resident = true;
    if (_phantom) {
        const PhantomTile held = _phantom->tile(global_index);
        planes   = held.planes;
        resident = held.resident;
    }
    const size_t channels = bytes_per_pixel(desc.format);
    if (!channels) throw std::runtime_error
        ("pixel format " + std::to_string(int(desc.format)) + " is not 8-bit RGB, BGR, RGBA or BGRA");
    const uint16_t plane = desc.z_plane == Z_PLANE_SHOWN ? shown_plane(planes) : desc.z_plane;
    if (planes && plane >= planes) throw std::runtime_error
        ("focal plane " + std::to_string(plane) + " was asked of a tile that carries " + std::to_string(planes));
    // AV1 alone codes several planes in one stream (D9); a frame claiming more under another encoding
    // would otherwise give one image for every plane.
    if (planes > 1 && table.encoding != TILE_ENCODING_AV1) throw std::runtime_error
        ("the tile's frame records " + std::to_string(planes) + " focal planes, which tile encoding " +
         std::to_string(int(table.encoding)) + " does not carry: one stream is one plane");
    return {
        .length         = table.tileLength,
        .bytes          = planes ? size_t(table.tileLength) * table.tileLength * channels : 0,
        .format         = desc.format,
        .encoding       = table.encoding,
        .z_plane        = plane,
        .z_planes       = planes,
        .scale          = table.extent.layers[desc.layer].scale,
        .global_index   = global_index,
        .resident       = resident,
    };
}
void Slide_t::read_tile(const TileReadDesc& desc, const TileReadInfo& info, Buffer& pixels) const
{
    if (!info.z_planes) { pixels = nullptr; return; }   // NULL_TILE: the tile is not encoded
    if (pixels && pixels->capacity() < info.bytes) throw std::runtime_error
        ("a buffer of " + std::to_string(pixels->capacity()) + " bytes was given for the " +
         std::to_string(info.bytes) + " the tile decodes to");
    if (!pixels) pixels = Iris::Create_strong_buffer(info.bytes);
    if (!pixels || !pixels->data()) throw std::runtime_error
        ("the " + std::to_string(info.bytes) + " bytes the tile decodes to could not be allocated");
    const std::span<const Iris::BYTE> stream = tile_stream(desc, info.global_index);
    const Buffer decoded = _context->decompress_tile({
        .compressed             = Iris::Wrap_weak_buffer_fom_data (stream.data(), stream.size()),
        .optionalDestination    = pixels,
        .desiredFormat          = info.format,
        .encoding               = info.encoding,
        .plane                  = info.z_plane,
        .length                 = info.length,
    });
    if (decoded != pixels) throw std::runtime_error("the decoder wrote to another buffer than the one given");
}
Buffer Slide_t::read_slide_tile(const SlideTileReadInfo &info) const
{
    const TileReadDesc desc {.slide = info.slide, .layer = info.layerIndex, .tile = info.tileIndex, .format = info.desiredFormat};
    const TileReadInfo read = tile_read_info(desc);
    if (!read.resident) throw std::runtime_error
        ("layer " + std::to_string(info.layerIndex) + ", tile " + std::to_string(info.tileIndex) +
         " has not arrived in the remote slide's cache yet: it is queued for fetching");
    if (!read.z_planes) throw std::runtime_error
        ("no tile at layer " + std::to_string(info.layerIndex) +
         ", tile " + std::to_string(info.tileIndex) + " (NULL_TILE)");
    // This call's destination is used when it is large enough and replaced by a new buffer otherwise.
    const bool is_large_enough = info.optionalDestination && info.optionalDestination->capacity() >= read.bytes;
    Buffer pixels = is_large_enough ? info.optionalDestination : nullptr;
    read_tile(desc, read, pixels);
    return pixels;
}
AssociatedImageInfo Slide_t::get_assoc_image_info (const std::string &image_label) const
{
    const auto& images   = _abstraction->images;
    const auto image_itr = images.find(image_label);
    if (image_itr == images.cend())
        throw std::runtime_error("get_assoc_image_info failed as there is no image with label \""+
                                 image_label + "\" within the slide file.");
    
    return image_itr->second.info;
}
Buffer Slide_t::get_assoc_image (const std::string &image_label) const
{
    std::span<const Iris::BYTE> stream;
    throw_if_failed(_parser.image(image_label, stream));
    return Copy_strong_buffer_from_data(stream.data(), stream.size());
}
Buffer Slide_t::read_assc_image (const AssociatedImageReadInfo &info) const
{
    const auto  image   = get_assoc_image_info(info.imageLabel);
    std::span<const Iris::BYTE> stream;
    throw_if_failed(_parser.image(info.imageLabel, stream));
    Buffer src          = Iris::Wrap_weak_buffer_fom_data (stream.data(), stream.size());
    
    // Initialize the write destination
    Buffer dst_buffer   = nullptr;
    const size_t dst_size = size_t(image.width) * image.height * bytes_per_pixel(info.desiredFormat);
    if (!dst_size) throw std::runtime_error
        ("pixel format " + std::to_string(int(info.desiredFormat)) + " is not 8-bit RGB, BGR, RGBA or BGRA");
    
    // Check to see if there is a destination provided to write into, and if that
    // destination buffer is sufficiently large to hold the unpacked data.
    if (info.optionalDestination && info.optionalDestination->capacity() >= dst_size)
            dst_buffer = info.optionalDestination;
    else    dst_buffer = Iris::Create_strong_buffer(dst_size);
    
    // Return the decompressed file structure
    dst_buffer = _context->decompress_image(DecompressImageInfo {
        .compressed             = src,
        .optionalDestination    = dst_buffer,
        .width                  = image.width,
        .height                 = image.height,
        .sourceFormat           = image.sourceFormat,
        .desiredFormat          = info.desiredFormat,
        .encoding               = image.encoding,
    });
    if (!dst_buffer) throw std::runtime_error
        ("Failed to decompress slide tile");
    
    return dst_buffer;
}
Iris::Result Slide_t::write_slide_annotation (const IrisSlide::Annotation &annotation)
{
    return codec_failure(SlideError::ANNOTATION_WRITE_UNSUPPORTED, "write_slide_annotation is not yet implemented");
}
} // END IRIS SLIDE NAMESPACE
