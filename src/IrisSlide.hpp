//
//  IrisSlide.hpp
//  Iris
//
//  Created by Ryan Landvater on 1/9/24.
//

#ifndef IrisSlideSlide_hpp
#define IrisSlideSlide_hpp
namespace IrisSlide {
class Slide_t {
    const Context                               _context;
    const Iris::File::Parser                    _parser;
    // The parser's one cached lift, set by the constructor: valid while
    // _parser lives, so every read below shares it and copies nothing.
    const Iris::File::Abstraction::File*        _abstraction = nullptr;
    // The cipher the files beside the slide carry (RTM Api_08), read when it opens, until
    // the slide's CIPHER block carries it; its refusal, if any, is what the cipher calls return.
    CipherFiles                                _cipher_files;
public:
    explicit Slide_t                  (const Context&, const Iris::File::Parser&, const std::filesystem::path& path = {});
    Slide_t                           (const Slide_t&) = delete;
    Slide_t operator =                (const Slide_t&) = delete;

    // Return codec version used to encode the slide
    Version             get_slide_codec_version () const;
    // Return the slide information
    SlideInfo           get_slide_info          () const;
    // Return the read handle this slide forwards to (the encoder passes an Iris
    // source's tiles through with it)
    const Iris::File::Parser& get_slide_parser  () const;
    // Return the slide's lifted structure (the parser's cached lift)
    const Iris::File::Abstraction::File& abstraction          () const;
    // Return the cipher the files beside the slide carry: its model, codebook and tiles' VQ indices (RTM Api_08)
    const CipherFiles& cipher_files         () const;
    // The tile's stream as the file stores it, weak over the mapping, with its info (RTM Api_07)
    TileGetInfo         get_tile                (const TileReadDesc&) const;
    // What a read of the tile writes, nothing decoded (RTM Api_04)
    TileReadInfo        tile_read_info          (const TileReadDesc&) const;
    // Decode the tile into pixels, the caller's buffer or a new one, as info (tile_read_info's) says
    void                read_tile               (const TileReadDesc&, const TileReadInfo& info, Buffer& pixels) const;
    // Read the slide tile entry to return a decompressed tile
    Buffer              read_slide_tile         (const SlideTileReadInfo&) const;
    // Get information about an associated image
    AssociatedImageInfo get_assoc_image_info    (const std::string& image_label) const;
    // Get the compressed associated image stream
    Buffer              get_assoc_image         (const std::string& image_label) const;
    // Read the associated image to return a decompressed image
    Buffer              read_assc_image         (const AssociatedImageReadInfo&) const;

    // Write a slide annotation to the file stream.
    Result              write_slide_annotation  (const IrisSlide::Annotation&);
};
} // END IRIS SLIDE NAMESPACE
#endif /* IrisSlideSlide_hpp */
