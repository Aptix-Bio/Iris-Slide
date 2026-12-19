// Copyright (c) 2025 Iris Developers, 2026 Aptix Bio
//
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
    // The slide's CIPHER block (RTM Api_08), each layer's entry read when it opens; its refusal,
    // if any, is what the cipher calls return.
    SlideCipher                                 _cipher;
    // RTM Phantom_06: a remote slide's phantom, which holds this slide and its tiles (D13); null for
    // a local file, whose tiles are the parser's.
    RemoteSlide_t* const                        _phantom = nullptr;
    // The tile's stream, in the parser's mapping or the phantom's arena; empty for a tile not encoded
    // and for a phantom's tile not yet landed.
    std::span<const Iris::BYTE> tile_stream     (const TileReadDesc&, std::uint64_t global_index) const;
public:
    explicit Slide_t                  (const Context&, const Iris::File::Parser&, RemoteSlide_t* phantom = nullptr);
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
    // Return the slide's cipher: each layer's entry, its model, codebook and VQ index table (RTM Api_08)
    const SlideCipher&  cipher                  () const;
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

    // RTM Phantom_06: the phantom this slide's tiles come from; null for a local file
    RemoteSlide_t*      phantom                 () const;

    // Write a slide annotation to the file stream.
    Result              write_slide_annotation  (const IrisSlide::Annotation&);
};
} // END IRIS SLIDE NAMESPACE
#endif /* IrisSlideSlide_hpp */
