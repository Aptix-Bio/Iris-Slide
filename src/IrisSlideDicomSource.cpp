// Copyright (c) 2026 Aptix Bio
//
//
//  IrisSlideDicomSource.cpp
//  Iris
//
//  The instance's frame index (DicomFrameIndex, a read-only memory map) gives each frame's bytes;
//  decode_frame decodes them by the instance's codec; the re-cut assembles 256-pixel tiles from the
//  decoded frames (recut_tile). libdicom reads only the instance's attributes (DicomSeries).
//
#include "IrisSlideDicomSource.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string>

#include "IrisSlideFrameCodec.hpp"

namespace IrisSlide {
namespace {
constexpr double MICRONS_PER_MILLIMETER = 1000.0;

[[noreturn]] void refuse (const DicomInstance& instance, const std::string& why)
{
    throw std::runtime_error("DICOM instance " + instance.path.string() + " " + why);
}
} // namespace

// RTM Encode_10
bool is_dicom_file (const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary);
    std::array<char, DICOM_PREFIX.size()> prefix {};
    file.seekg(std::streamoff(DICOM_PREAMBLE));
    const bool is_read = static_cast<bool>(file.read(prefix.data(), prefix.size()));
    return is_read && std::string_view(prefix.data(), prefix.size()) == DICOM_PREFIX;
}

std::unique_ptr<Source> open_dicom_source (const std::filesystem::path& path)
{
    const auto series = read_dicom_series(path);
    return std::make_unique<DicomSource>(highest_volume(series));
}

// RTM Encode_10, Dicom_05
DicomSource::DicomSource (const DicomInstance& instance) :
_codec          (source_codec(instance.transfer_syntax)),   // refuses a syntax outside the table
_color          (frame_color(_codec, instance.photometric)),
_grid           {.width = instance.total_columns, .height = instance.total_rows,
                 .frame = {.columns = instance.columns, .rows = instance.rows}},
_measurements   {.microns_per_pixel = instance.spacing ? instance.spacing->column_mm * MICRONS_PER_MILLIMETER : 0.0,
                 .magnification     = instance.objective_power,
                 .microns_between_planes = instance.focal_planes > 1 ? instance.plane_spacing_mm * MICRONS_PER_MILLIMETER : 0.0,
                 .icc_profile       = instance.icc_profile},
_index          (instance.path, instance.frames)
{
    check_tiled_full(instance);
    // A slide records one microns-per-pixel value (IFE MICRONS_PIXEL): a pixel that is not square
    // would misstate one axis, so it is refused instead of averaged or taken from one axis.
    if (!instance.spacing)
        refuse(instance, "has no Pixel Spacing (SharedFunctionalGroupsSequence › PixelMeasuresSequence); "
                         "the slide's physical scale comes from it");
    if (instance.spacing->row_mm != instance.spacing->column_mm)
        refuse(instance, "has Pixel Spacing " + std::format("{:g}", instance.spacing->row_mm) + " mm (rows) by " +
                         std::format("{:g}", instance.spacing->column_mm) + " mm (columns); a slide records one square pixel size");
    if (instance.columns == 0 || instance.rows == 0)
        refuse(instance, "declares frames of " + std::to_string(instance.columns) + " x " +
                         std::to_string(instance.rows) + " pixels");
    _frames_across = static_cast<std::uint32_t>((instance.total_columns + instance.columns - 1) / instance.columns);
    const auto frames_down = static_cast<std::uint32_t>((instance.total_rows + instance.rows - 1) / instance.rows);
    if (instance.focal_planes == 0) refuse(instance, "declares 0 focal planes (TotalPixelMatrixFocalPlanes)");
    _planes = instance.focal_planes;
    _frames_per_plane = std::uint64_t{_frames_across} * frames_down;
    // NumberOfFrames is 32 bits, so a plane count whose frames would pass it cannot match; testing
    // it first keeps the product below from wrapping (frames per plane and planes each reach 2^32 - 1).
    if (_frames_per_plane > std::numeric_limits<std::uint32_t>::max() / _planes ||
        std::uint64_t{instance.frames} != _frames_per_plane * _planes)
        refuse(instance, "holds " + std::to_string(instance.frames) + " frames where " + std::to_string(_planes) +
                         " focal plane(s) of " + std::to_string(_frames_across) + " x " + std::to_string(frames_down) + " are read");
}

std::uint64_t DicomSource::read_scratch_bytes () const noexcept
{
    // A tile crosses at most ceil(255 / frame) + 1 frames on each axis, each held decoded (RGB8),
    // plus one frame's fragments joined; a compressed frame is read in place from the map.
    const std::uint64_t across = (RECUT_TILE - 1) / _grid.frame.columns + 2;
    const std::uint64_t down   = (RECUT_TILE - 1) / _grid.frame.rows + 2;
    return (across * down + 1) * std::uint64_t{_grid.frame.columns} * _grid.frame.rows * RGB_BYTES;
}


// RTM Encode_13
std::optional<Source::FrameGrid> DicomSource::frame_grid () const noexcept
{
    return FrameGrid {.frame_columns = _grid.frame.columns, .frame_rows = _grid.frame.rows, .frames_across = _frames_across,
                      .frames_down = static_cast<std::uint32_t>(_frames_per_plane / _frames_across)};
}

void DicomSource::decode_frame_rgb (std::uint32_t column, std::uint32_t row, std::uint32_t plane, std::span<std::uint8_t> rgb)
{
    std::vector<std::uint8_t> joined;   // a frame in several fragments is joined here
    decode_frame(_codec, _color, _index.frame(static_cast<std::uint32_t>(plane * _frames_per_plane + std::uint64_t{row} * _frames_across + column), joined),
                 _grid.frame, rgb);
}

// RTM Encode_34
std::span<const std::uint8_t> DicomSource::frame_codestream (std::uint32_t column, std::uint32_t row, std::uint32_t plane,
                                                           std::vector<std::uint8_t>& joined)
{
    if (_codec != SourceCodec::HTJ2K || _color != FrameColor::YCBCR) return {};
    return _index.frame(static_cast<std::uint32_t>(plane * _frames_per_plane + std::uint64_t{row} * _frames_across + column), joined);
}

void DicomSource::read_tile (std::uint32_t x, std::uint32_t y, std::span<std::uint8_t> rgba)
{
    // RTM Encode_13: one plane after another, each from its own run of frames, into its own slice.
    if (rgba.size() != std::size_t{_planes} * TILE_BYTES)
        throw std::invalid_argument("a tile of " + std::to_string(_planes) + " plane(s) takes " +
                                    std::to_string(std::size_t{_planes} * TILE_BYTES) + " bytes; " + std::to_string(rgba.size()) + " were given");
    for (std::uint32_t plane = 0; plane < _planes; ++plane)
        read_plane(x, y, plane, rgba.subspan(std::size_t{plane} * TILE_BYTES, TILE_BYTES));
}

void DicomSource::read_plane (std::uint32_t x, std::uint32_t y, std::uint32_t plane, std::span<std::uint8_t> rgba)
{
    // The frames under the tile: from its first pixel to its last within the slide.
    const std::uint64_t left = std::uint64_t{x} * RECUT_TILE, top = std::uint64_t{y} * RECUT_TILE;
    if (left >= _grid.width || top >= _grid.height)
        throw std::runtime_error("tile (" + std::to_string(x) + ", " + std::to_string(y) + ") lies beyond the slide");
    const auto first_column = static_cast<std::uint32_t>(left / _grid.frame.columns);
    const auto first_row    = static_cast<std::uint32_t>(top / _grid.frame.rows);
    const auto last_column  = static_cast<std::uint32_t>((std::min<std::uint64_t>(left + RECUT_TILE, _grid.width) - 1) / _grid.frame.columns);
    const auto last_row     = static_cast<std::uint32_t>((std::min<std::uint64_t>(top + RECUT_TILE, _grid.height) - 1) / _grid.frame.rows);
    const std::uint32_t columns = last_column - first_column + 1;
    std::vector<std::vector<std::uint8_t>> frames(std::size_t{columns} * (last_row - first_row + 1));
    std::vector<std::uint8_t> joined;   // a frame in several fragments is joined here
    for (std::uint32_t row = first_row; row <= last_row; ++row)
        for (std::uint32_t column = first_column; column <= last_column; ++column) {
            auto& pixels = frames[(row - first_row) * columns + (column - first_column)];
            pixels.resize(std::size_t{_grid.frame.columns} * _grid.frame.rows * RGB_BYTES);
            decode_frame(_codec, _color, _index.frame(static_cast<std::uint32_t>(plane * _frames_per_plane + row * _frames_across + column), joined),
                         _grid.frame, pixels);
        }
    recut_tile(_grid, x, y,
               [&frames, first_row, first_column, columns](std::uint32_t column, std::uint32_t row) {
                   return std::span<const std::uint8_t>(frames[(row - first_row) * columns + (column - first_column)]);
               },
               rgba);
}
} // END IRIS SLIDE NAMESPACE
