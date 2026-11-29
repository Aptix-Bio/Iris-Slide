//
//  IrisSlideXuastcTiles.cpp
//  Iris
//
// RTM Encode_14, Encode_12
#include "IrisSlideXuastcTiles.hpp"

#include <stdexcept>
#include <string>

#include <basisu/encoder/basisu_enc.h>
#include <basisu/encoder/basisu_astc_ldr_encode.h>

#include "IrisSlideEncoderOptions.hpp"
#include "IrisSlideUastcTiles.hpp"

namespace IrisSlide {
std::vector<std::uint8_t> encode_xuastc_tile (std::span<const std::uint8_t> rgba, const XuastcTileDesc& desc)
{
    if (rgba.size() != TILE_BYTES)
        throw std::invalid_argument("an XUASTC tile takes " + std::to_string(TILE_BYTES) + " bytes of RGBA; " +
                                    std::to_string(rgba.size()) + " bytes were given");
    if (desc.quality < QUALITY_MIN || desc.quality > QUALITY_MAX)
        throw std::invalid_argument("quality " + std::to_string(desc.quality) + " is outside " + std::to_string(QUALITY_MIN) +
                                    " to " + std::to_string(QUALITY_MAX));
    if (desc.effort > EFFORT_MAX)
        throw std::invalid_argument("effort " + std::to_string(int(desc.effort)) + " is outside " + std::to_string(int(EFFORT_MIN)) +
                                    " to " + std::to_string(int(EFFORT_MAX)));
    initialise_basis_universal();

    basisu::astc_ldr::astc_ldr_encode_config config;
    // 4x4, the footprint of every UASTC tile and the one BC7 is transcoded to directly for every
    // block (D19; decided 2026-11-28, D31, another footprint left until a reader takes it; IFE's
    // OD-T3 leaves the footprint open).
    config.m_astc_block_width  = BLOCK_EDGE;
    config.m_astc_block_height = BLOCK_EDGE;
    config.m_astc_decode_mode_srgb = false;   // linear, as the UASTC tiles are unpacked
    config.m_compressed_syntax = basist::astc_ldr_t::xuastc_ldr_syntax::cFullZStd;
    config.m_effort_level = XUASTC_EFFORT_OFFSET + desc.effort;
    config.m_use_dct = desc.quality < static_cast<std::uint32_t>(QUALITY_MAX);
    config.m_dct_quality = static_cast<float>(desc.quality);

    const basisu::image image(rgba.data(), RECUT_TILE, RECUT_TILE, RGBA_BYTES);
    basisu::uint8_vec stream;
    basisu::vector2D<astc_helpers::log_astc_block> blocks;
    basisu::job_pool one_thread(1);   // the calling thread alone, so the stream does not depend on thread timing (D24)
    if (!basisu::astc_ldr::compress_image(image, stream, blocks, config, one_thread))
        throw std::runtime_error("Basis Universal's XUASTC encoder failed on a " + std::to_string(RECUT_TILE) + "-pixel tile");
    return std::vector<std::uint8_t>(stream.begin(), stream.end());
}
} // namespace IrisSlide
