//
//  IrisSlidePrivTypes.hpp
//  Iris
//
//  Created by Ryan Landvater on 1/10/24.
//

#ifndef IrisSlidePrivTypes_h
#define IrisSlidePrivTypes_h
namespace IrisSlide {

struct CompressTileInfo {
    Buffer          pixelArray          = NULL;
//    Buffer          destinationOptional = NULL;
    Format          format              = Iris::FORMAT_UNDEFINED;
    Encoding        encoding            = TILE_ENCODING_UNDEFINED;
    Quality         quality             = QUALITY_DEFAULT;
    Subsampling     subsampling         = SUBSAMPLE_DEFAULT;
};
struct DecompressTileInfo {
    Buffer          compressed          = NULL;
    Buffer          optionalDestination = NULL;
    TileLayout      layout              = TileLayout::RGBA8;   // what the read writes
    Encoding        encoding            = TILE_ENCODING_UNDEFINED;
    uint16_t        plane               = 0;    // the focal plane of a Z-stacked (AV1) tile, in Z order
    uint32_t        length              = TILE_PIX_LENGTH;  // the tile length, the file's TILE_LENGTH
    uint16_t        mip_levels          = 1;    // a UASTC tile's levels, the file's MIP_LEVELS (0 and 1: level 0 alone)
};
struct CompressImageInfo {
    Buffer          pixelArray          = NULL;
//    Buffer          destinationOptional = NULL;
    uint32_t        width               = 0;
    uint32_t        height              = 0;
    Format          format              = Iris::FORMAT_UNDEFINED;
    ImageEncoding   encoding            = IMAGE_ENCODING_UNDEFINED;
    Quality         quality             = QUALITY_DEFAULT;
    Subsampling     subsampling         = SUBSAMPLE_DEFAULT;
};
struct DecompressImageInfo {
    Buffer          compressed          = NULL;
    Buffer          optionalDestination = NULL;
    uint32_t        width               = 0;
    uint32_t        height              = 0;
    Format          sourceFormat        = Iris::FORMAT_UNDEFINED;
    Format          desiredFormat       = Iris::FORMAT_UNDEFINED;
    ImageEncoding   encoding            = IMAGE_ENCODING_UNDEFINED;
};
} // END IRIS SLIDE NAMESPACE
#endif /* IrisSlidePrivTypes_h */
