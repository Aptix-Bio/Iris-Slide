//
//  IrisSlideUastcTiles.cpp
//  Iris
//
// RTM Encode_14, Encode_12
#include "IrisSlideUastcTiles.hpp"

#include <bit>
#include <cstring>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>

#include <zstd.h>
#include <basisu/encoder/basisu_enc.h>
#include <basisu/encoder/basisu_uastc_enc.h>

#include "IrisSlideEncoderOptions.hpp"
#include "IrisSlideReduce.hpp"

namespace IrisSlide {
namespace {
constexpr std::size_t BLOCK_PIXELS = UASTC_BLOCK_EDGE * UASTC_BLOCK_EDGE;
/// The rate-distortion lambda per point of quality below QUALITY_MAX (UastcTileDesc).
constexpr float LAMBDA_PER_QUALITY = 0.05f;

/// Basis Universal's tables, built once per process before the first block is packed.
void initialise_basis()
{
    static std::once_flag once;
    std::call_once(once, [] {
        if (!basisu::basisu_encoder_init()) throw std::runtime_error("Basis Universal's encoder failed to initialise");
    });
}

/// The pixels of block (bx, by) of a @p length-pixel RGBA8 level, the edge pixel repeated where
/// the block passes the level's edge (a level of 4 pixels or more fills its blocks exactly).
void block_pixels(std::span<const std::uint8_t> level, std::uint32_t length, std::uint32_t bx, std::uint32_t by,
                  basisu::color_rgba* out)
{
    for (std::uint32_t i = 0; i < BLOCK_PIXELS; ++i) {
        const std::uint32_t x = std::min(bx * UASTC_BLOCK_EDGE + i % UASTC_BLOCK_EDGE, length - 1);
        const std::uint32_t y = std::min(by * UASTC_BLOCK_EDGE + i / UASTC_BLOCK_EDGE, length - 1);
        std::memcpy(&out[i], &level[(std::size_t{y} * length + x) * RGBA_BYTES], RGBA_BYTES);
    }
}

/// Level @p level (@p length pixels) packed as UASTC blocks in raster order into @p out, then
/// passed through the rate-distortion step on this thread when @p lambda is above zero.
void pack_level(std::span<const std::uint8_t> level, std::uint32_t length, std::uint32_t flags, float lambda,
                std::span<std::uint8_t> out)
{
    const std::uint32_t across = (length + UASTC_BLOCK_EDGE - 1) / UASTC_BLOCK_EDGE;
    const std::size_t blocks = std::size_t{across} * across;
    std::vector<basisu::color_rgba> pixels(blocks * BLOCK_PIXELS);
    std::vector<basist::uastc_block> packed(blocks);
    for (std::uint32_t by = 0; by < across; ++by)
        for (std::uint32_t bx = 0; bx < across; ++bx) {
            const std::size_t index = std::size_t{by} * across + bx;
            block_pixels(level, length, bx, by, &pixels[index * BLOCK_PIXELS]);
            basisu::encode_uastc(reinterpret_cast<const std::uint8_t*>(&pixels[index * BLOCK_PIXELS]), packed[index], flags);
        }
    if (lambda > 0) {
        basisu::uastc_rdo_params params;
        params.m_lambda = lambda;
        // No job pool: Basis Universal's serial path, so the result does not depend on thread timing (D24).
        if (!basisu::uastc_rdo(static_cast<std::uint32_t>(blocks), packed.data(), pixels.data(), params, flags, nullptr, 0))
            throw std::runtime_error("Basis Universal's rate-distortion pass failed on a level of " + std::to_string(length) +
                                     " pixels");
    }
    static_assert(sizeof(basist::uastc_block) == UASTC_BLOCK_BYTES, "a UASTC block is 16 bytes");
    std::memcpy(out.data(), packed.data(), blocks * UASTC_BLOCK_BYTES);
}
} // namespace

std::uint32_t default_mip_levels (std::uint32_t layer_step)
{
    if (layer_step < 2 || !std::has_single_bit(layer_step))
        throw std::invalid_argument("layer step " + std::to_string(layer_step) + " is not a power of two from 2");
    return static_cast<std::uint32_t>(std::countr_zero(layer_step)) + 1;
}

std::size_t uastc_level_bytes (std::uint32_t length, std::uint32_t level) noexcept
{
    const std::size_t across = ((length >> level) + UASTC_BLOCK_EDGE - 1) / UASTC_BLOCK_EDGE;
    return across * across * UASTC_BLOCK_BYTES;
}

std::vector<std::vector<std::uint8_t>> uastc_tile_levels (std::span<const std::uint8_t> rgba, std::uint32_t mip_levels)
{
    constexpr std::size_t TILE_BYTES = std::size_t{RECUT_TILE} * RECUT_TILE * RGBA_BYTES;
    if (rgba.size() != TILE_BYTES)
        throw std::invalid_argument("a UASTC tile takes " + std::to_string(TILE_BYTES) + " bytes of RGBA; " +
                                    std::to_string(rgba.size()) + " bytes were given");
    if (mip_levels < 1 || mip_levels > UASTC_LEVELS_MAX)
        throw std::invalid_argument(std::to_string(mip_levels) + " mip levels: a " + std::to_string(RECUT_TILE) +
                                    "-pixel UASTC tile takes 1 to " + std::to_string(UASTC_LEVELS_MAX) +
                                    ", its coarsest level at least one 4-pixel block");
    std::vector<std::vector<std::uint8_t>> levels{std::vector<std::uint8_t>(rgba.begin(), rgba.end())};
    // Each lower level is D15's reduction of the level above read as a one-tile layer of its own
    // size: the region's coordinates past that size clamp to its edge, so the reduced tile's
    // top-left (length / 2)² pixels are the level's, and the rest is discarded.
    std::vector<std::uint8_t> above(TILE_BYTES), region(std::size_t{REDUCE_REGION} * REDUCE_REGION * RGBA_BYTES),
                              reduced(TILE_BYTES);
    for (std::uint32_t level = 1; level < mip_levels; ++level) {
        const std::uint32_t length = RECUT_TILE >> (level - 1), half = length / 2;
        const auto& source = levels.back();
        for (std::uint32_t y = 0; y < length; ++y)
            std::memcpy(&above[std::size_t{y} * RECUT_TILE * RGBA_BYTES], &source[std::size_t{y} * length * RGBA_BYTES],
                        std::size_t{length} * RGBA_BYTES);
        gather_region(LayerSize{.width = length, .height = length}, 0, 0,
                      [&above](std::uint32_t, std::uint32_t) { return std::span<const std::uint8_t>(above); }, region);
        reduce_2x(region, reduced);
        std::vector<std::uint8_t> next(std::size_t{half} * half * RGBA_BYTES);
        for (std::uint32_t y = 0; y < half; ++y)
            std::memcpy(&next[std::size_t{y} * half * RGBA_BYTES], &reduced[std::size_t{y} * RECUT_TILE * RGBA_BYTES],
                        std::size_t{half} * RGBA_BYTES);
        levels.push_back(std::move(next));
    }
    return levels;
}

std::vector<std::uint8_t> encode_uastc_tile (std::span<const std::uint8_t> rgba, const UastcTileDesc& desc)
{
    if (desc.quality < QUALITY_MIN || desc.quality > QUALITY_MAX)
        throw std::invalid_argument("quality " + std::to_string(desc.quality) + " is outside " + std::to_string(QUALITY_MIN) +
                                    " to " + std::to_string(QUALITY_MAX));
    if (desc.effort > UASTC_EFFORT_MAX)
        throw std::invalid_argument("effort " + std::to_string(desc.effort) + ": a UASTC encode takes 0 to " +
                                    std::to_string(UASTC_EFFORT_MAX) + ", Basis Universal's pack levels");
    const auto levels = uastc_tile_levels(rgba, desc.mip_levels);
    initialise_basis();
    const std::uint32_t flags = desc.effort;   // cPackUASTCLevelFastest (0) to cPackUASTCLevelVerySlow (4)
    const float lambda = LAMBDA_PER_QUALITY * static_cast<float>(QUALITY_MAX - static_cast<int>(desc.quality));

    std::size_t content = 0;
    for (std::uint32_t level = 0; level < desc.mip_levels; ++level) content += uastc_level_bytes(RECUT_TILE, level);
    std::vector<std::uint8_t> blocks(content);
    std::size_t offset = 0;
    for (std::uint32_t level = 0; level < desc.mip_levels; ++level) {
        const std::size_t bytes = uastc_level_bytes(RECUT_TILE, level);
        pack_level(levels[level], RECUT_TILE >> level, flags, lambda, std::span(blocks).subspan(offset, bytes));
        offset += bytes;
    }

    // One frame, its content size in its header (ZSTD_compress writes it), compressed on this thread.
    std::vector<std::uint8_t> stream(ZSTD_compressBound(blocks.size()));
    const std::size_t written = ZSTD_compress(stream.data(), stream.size(), blocks.data(), blocks.size(), UASTC_ZSTD_LEVEL);
    if (ZSTD_isError(written))
        throw std::runtime_error(std::string("Zstandard failed on a UASTC tile: ") + ZSTD_getErrorName(written));
    stream.resize(written);
    return stream;
}
} // namespace IrisSlide
