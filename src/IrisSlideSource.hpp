// Copyright (c) 2026 Aptix Bio
//
//
//  IrisSlideSource.hpp
//  Iris
//
//  The rebuilt encoder's one way in (ARCHITECTURE D14): every slide it encodes, whatever its
//  container and codec, is a Source, and open_source is the only code that knows file formats.
//  A source kind is one row of open_source's table and one module; removing a kind removes its
//  row and its module, and nothing else in the encoder changes.
//
#ifndef IrisSlideSource_hpp
#define IrisSlideSource_hpp
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <vector>
#include <stdexcept>
#include <string>

#include "IrisSlideGeometry.hpp"

namespace IrisSlide {
// RTM Encode_10
/// What a source says about its pixels' physical size and color, at its highest resolution.
/// Patient and acquisition attributes are not read: the encoder writes only the caller's I2S
/// attributes (decided 2026-11-27, D2).
struct SourceMeasurements {
    double      microns_per_pixel = 0.0;   ///< 0 when the source does not say
    double      magnification     = 0.0;   ///< the objective's power; 0 when the source does not say
    double      microns_between_planes = 0.0;   ///< a Z-stack's focal-plane spacing; 0 for one plane or unsaid
    std::string icc_profile;               ///< ICC.1 bytes, verbatim; empty when the source has none
};

/// A slide's highest-resolution layer, read as 256-pixel RGBA8 tiles, each with every focal plane
/// the slide has (a Z-stack; one plane otherwise). read_tile is the whole of a tile's reading: one
/// call takes the source data under the tile, decodes it and assembles every plane of the tile, so
/// a worker that claims a tile does all of it on its own thread. It is safe to call from any
/// number of threads at once, for any tiles, in any order.
class Source {
public:
    virtual ~Source () = default;
    /// The layer's size in pixels.
    virtual LayerSize size () const noexcept = 0;
    virtual const SourceMeasurements& measurements () const noexcept = 0;
    /// The focal planes every tile has: 1, or a Z-stack's count (RTM Encode_13).
    virtual std::uint32_t planes () const noexcept = 0;
    /// Tile (x, y) into @p rgba (planes() × RECUT_TILE² × 4 bytes): each focal plane's tile in Z
    /// order, the lowest plane first, white beyond the slide. Throws std::runtime_error naming
    /// what did not read or decode.
    virtual void read_tile (std::uint32_t x, std::uint32_t y, std::span<std::uint8_t> rgba) = 0;
    /// The most memory one read_tile call holds while it runs, beyond the planes it writes: the
    /// encoder charges it to its byte budget for every tile being read.
    virtual std::uint64_t read_scratch_bytes () const noexcept = 0;

    // RTM Encode_13 (FrameCache_47.6): a source stored as a grid of frames offers it, so the encoder decodes each frame
    // once and writes its parts into every 256-pixel tile it overlaps.
    /// The frame grid: frames frame_columns x frame_rows pixels, frames_across x frames_down of them, over the
    /// layer's size(); nothing for a source that is not a grid of frames.
    struct FrameGrid {
        std::uint32_t frame_columns = 0, frame_rows = 0, frames_across = 0, frames_down = 0;
    };
    virtual std::optional<FrameGrid> frame_grid () const noexcept { return std::nullopt; }
    /// Frame (column, row) of focal plane @p plane, decoded into @p rgb (frame_columns x frame_rows x 3 bytes,
    /// interleaved RGB8). Any thread, several at once. Throws std::runtime_error naming what did not decode.
    virtual void decode_frame_rgb (std::uint32_t column, std::uint32_t row, std::uint32_t plane, std::span<std::uint8_t> rgb)
    {
        (void)column; (void)row; (void)plane; (void)rgb;
        throw std::runtime_error("this source is not a grid of frames");
    }
    /// RTM Encode_34: frame (column, row) of focal plane @p plane as its HTJ2K codestream, for the device hooks,
    /// joined into @p joined where it lies in several fragments; empty for a frame that is not HTJ2K with the color
    /// transform its photometric declares, which the caller decodes with decode_frame_rgb. Any thread.
    virtual std::span<const std::uint8_t> frame_codestream (std::uint32_t column, std::uint32_t row, std::uint32_t plane,
                                                            std::vector<std::uint8_t>& joined)
    {
        (void)column; (void)row; (void)plane; (void)joined;
        return {};
    }
};

/// The Source for the slide at @p path: the first row of the source table whose kind recognizes
/// the file opens it. Throws std::runtime_error naming the path and every kind that declined it.
std::unique_ptr<Source> open_source (const std::filesystem::path& path);
} // END IRIS SLIDE NAMESPACE
#endif /* IrisSlideSource_hpp */
