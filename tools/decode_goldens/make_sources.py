# Copyright (c) 2026 Aptix Bio
#
# RTM Testing_05
"""The decode goldens' two sources: 8 x 8-tile whole-slide instances cut from a lossless slide's tissue.

DecodeGoldens_30 (GoldenRecipe_30.8). A 2048 x 2048 window of tissue is taken from the source slide as its 9 x 9 block
of 240-pixel frames from a given frame (column, row), each frame's HTJ2K bytes copied unchanged,
so nothing is re-encoded. Tissue is high-entropy, so a decoder or an encoder path that diverges
shows in the goldens. The new instance's total pixel matrix is 2048 pixels on a side, so its last
frame row and column run past the matrix as a real slide's do, and the encoder re-cuts the
240-pixel frames to its 256-pixel tiles.

The Z-stack is made from the same window, in Z order -2 to +2 (DICOM PS3.3 C.8.12.4.1.1): each
plane is the window moved by its own drift and Gaussian-blurred by its own sigma (STACK), so no two
planes are alike and a reader that reverses or mirrors the Z order is caught. A stack blurred alike
either side of focus has planes -k and +k byte-identical and cannot show the order. Its frames are
encoded with the converter's lossless HTJ2K settings (htj2k.py). Written under the set's folder:

  src/grid_8x8/grid_8x8.dcm        one focal plane, 81 frames
  src/grid_8x8_z5/grid_8x8_z5.dcm  five focal planes, 405 frames
  src/<name>.rgb                   the exact pixels: planes x 64 tiles x 256 x 256 x RGB, row-major

The UIDs derive from the sources' names, so the same source slide and window give the same bytes
under the pinned libraries (requirements.txt).
"""

from __future__ import annotations

import hashlib
from collections.abc import Sequence
from dataclasses import dataclass
from pathlib import Path
from typing import TYPE_CHECKING

from decode_goldens.dicom_frames import Frames, frames_to_cover, require, written_atomically
from decode_goldens.htj2k import Htj2kOptions, decode_frame, encode_lossless, options_for
from decode_goldens.layout import SINGLE_PLANE, Z_STACK, rgb_path, source_path

if TYPE_CHECKING:
    import numpy as np
    from numpy.typing import NDArray
    from pydicom import FileDataset

# The encoder's tile length, and the window's tiles on a side.
TILE = 256
TILES = 8
SIDE = TILE * TILES
CHANNELS = 3
# The goldens' window's top-left frame (column, row) in the source slide, inside its largest tissue
# section (chosen 2026-11-28 by eye on the source's layer-3 thumbnail; README.md, The set).
DEFAULT_ORIGIN = (36, 26)
# The SOP Class UID of VL Whole Slide Microscopy Image Storage (DICOM PS3.6 Table A-1).
WSI_STORAGE = "1.2.840.10008.5.1.4.1.1.77.1.6"
IMAGE_TYPE = ("DERIVED", "PRIMARY", "VOLUME", "NONE")
# The attributes of the source's frames that the cut keeps unchanged.
COPIED = ("SamplesPerPixel", "PhotometricInterpretation", "PlanarConfiguration", "Rows", "Columns",
          "BitsAllocated", "BitsStored", "HighBit", "PixelRepresentation")
PREAMBLE = bytes(128)
STACK_SPACING_MM = 0.001


@dataclass(frozen=True)
class Plane:
    """A focal plane of the Z-stack: its Z, its Gaussian blur's sigma in pixels, and the window's
    lateral drift (x, y) in pixels, as a real stack's stage drifts between focal planes; the drift
    also gives the inter frames motion to code."""

    z: int
    sigma: float
    drift: tuple[int, int]


# In focus at Z 0, the blur growing faster below focus than above.
STACK = (
    Plane(-2, 2.0, (-6, 4)),
    Plane(-1, 1.0, (-3, 2)),
    Plane(0, 0.0, (0, 0)),
    Plane(1, 0.6, (2, -3)),
    Plane(2, 1.4, (5, -5)),
)

# A UID is the pydicom root followed by the decimal SHA-512 of its parts, cut to DICOM's 64
# characters: pydicom 3.0.2's generate_uid(entropy_srcs=...) (pydicom/uid.py), written out so the
# derivation imports with the standard library and its test holds the pinned sources' UIDs.
UID_ROOT = "1.2.826.0.1.3680043.8.498."
UID_LENGTH = 64
# The study both sources belong to.
STUDY = "iris-golden-study"


def derived_uid(*parts: str) -> str:
    """The UID derived from `parts`, the same for the same parts."""
    digest = hashlib.sha512("".join(parts).encode("utf-8")).hexdigest()
    return f"{UID_ROOT}{int(digest, 16)}"[:UID_LENGTH]


def stack_margin() -> int:
    """The window's padding on every side: the largest drift on either axis."""
    return max(max(abs(plane.drift[0]), abs(plane.drift[1])) for plane in STACK)


def crop_origin(plane: Plane, margin: int) -> tuple[int, int]:
    """The (row, column) in the window padded by `margin` at which `plane`'s cut starts, so its
    content sits moved by its drift."""
    return margin - plane.drift[1], margin - plane.drift[0]


def cut_window(source: Frames, origin: tuple[int, int], per_side: int) -> list[bytes]:
    """The source's frames of the window at `origin`, `per_side` on a side, row-major, as stored."""
    return [source.frame(0, origin[0] + x, origin[1] + y) for y in range(per_side) for x in range(per_side)]


def decode_mosaic(frames: Sequence[bytes], per_side: int, frame_side: int) -> NDArray[np.uint8]:
    """One plane's frames, row-major, decoded into one image."""
    import numpy as np

    mosaic = np.empty((per_side * frame_side, per_side * frame_side, CHANNELS), np.uint8)
    for index, frame in enumerate(frames):
        y, x = divmod(index, per_side)
        pixels = decode_frame(frame, f"frame ({x}, {y})")
        mosaic[y * frame_side:(y + 1) * frame_side, x * frame_side:(x + 1) * frame_side] = pixels
    return mosaic


def _blurred(pixels: NDArray[np.uint8], sigma: float) -> NDArray[np.uint8]:
    """`pixels` under Pillow's Gaussian blur of radius `sigma`; a sigma of 0 leaves them as they are."""
    import numpy as np
    from PIL import Image, ImageFilter

    if sigma == 0:
        return pixels
    image = Image.fromarray(np.ascontiguousarray(pixels)).filter(ImageFilter.GaussianBlur(radius=sigma))
    return np.asarray(image)


def stack_frames(window: Sequence[bytes], per_side: int, frame_side: int, options: Htj2kOptions) -> list[bytes]:
    """The window's frames as the STACK's planes in Z order, each plane's frames row-major, encoded
    losslessly under `options`."""
    import numpy as np

    mosaic = decode_mosaic(window, per_side, frame_side)
    margin = stack_margin()
    padded = np.pad(mosaic, ((margin, margin), (margin, margin), (0, 0)), mode="edge")
    frames = []
    for plane in STACK:
        row, column = crop_origin(plane, margin)
        pixels = _blurred(padded[row:row + mosaic.shape[0], column:column + mosaic.shape[1]], plane.sigma)
        for index in range(per_side * per_side):
            y, x = divmod(index, per_side)
            frame = np.ascontiguousarray(pixels[y * frame_side:(y + 1) * frame_side, x * frame_side:(x + 1) * frame_side])
            frames.append(encode_lossless(frame, options, f"plane {plane.z}, frame ({x}, {y})"))
    return frames


def tile_pixels(frames: Sequence[bytes], planes: int, per_side: int, frame_side: int) -> NDArray[np.uint8]:
    """The pixels the frames decode to as planes x 64 tiles x 256 x 256 x RGB, in the encoder's tile
    order (row-major)."""
    import numpy as np

    pixels = np.empty((planes, TILES * TILES, TILE, TILE, CHANNELS), np.uint8)
    frames_per_plane = per_side * per_side
    for plane in range(planes):
        mosaic = decode_mosaic(frames[plane * frames_per_plane:(plane + 1) * frames_per_plane], per_side, frame_side)
        for tile in range(TILES * TILES):
            y, x = divmod(tile, TILES)
            pixels[plane, tile] = mosaic[y * TILE:(y + 1) * TILE, x * TILE:(x + 1) * TILE]
    return pixels


def instance(name: str, source: Frames, frames: list[bytes], planes: int) -> FileDataset:
    """A TILED_FULL whole-slide instance named `name` holding `frames`, its frame attributes and
    shared functional groups (pixel spacing among them) the source's, its UIDs derived from `name`."""
    import pydicom
    from pydicom.dataset import Dataset, FileMetaDataset
    from pydicom.encaps import encapsulate_extended
    from pydicom.uid import UID

    original = source.dataset
    sop = derived_uid(name, "sop")
    meta = FileMetaDataset()
    meta.MediaStorageSOPClassUID = UID(WSI_STORAGE)
    meta.MediaStorageSOPInstanceUID = UID(sop)
    meta.TransferSyntaxUID = original.file_meta.TransferSyntaxUID
    dataset = pydicom.FileDataset(name, Dataset(), file_meta=meta, preamble=PREAMBLE)
    dataset.ImageType = list(IMAGE_TYPE)
    dataset.SOPClassUID = WSI_STORAGE
    dataset.SOPInstanceUID = sop
    dataset.StudyInstanceUID = derived_uid(STUDY)
    dataset.SeriesInstanceUID = derived_uid(name, "series")
    dataset.Modality = "SM"
    dataset.DimensionOrganizationType = "TILED_FULL"
    for keyword in COPIED:
        setattr(dataset, keyword, getattr(original, keyword))
    dataset.TotalPixelMatrixColumns = SIDE
    dataset.TotalPixelMatrixRows = SIDE
    dataset.TotalPixelMatrixFocalPlanes = planes
    if planes > 1:
        dataset.DistanceBetweenFocalPlanes = STACK_SPACING_MM
    dataset.SharedFunctionalGroupsSequence = original.SharedFunctionalGroupsSequence
    dataset.NumberOfFrames = len(frames)
    dataset.PixelData, dataset.ExtendedOffsetTable, dataset.ExtendedOffsetTableLengths = encapsulate_extended(frames)
    dataset["PixelData"].is_undefined_length = True
    dataset["PixelData"].VR = "OB"
    return dataset


def make_sources(slide: Path, origin: tuple[int, int], folder: Path) -> list[str]:
    """Writes both sources and their pixels into the set's `folder` from the window of `slide` at
    `origin`; one line per source."""
    source = Frames.read(slide)
    original = source.dataset
    require(original, (*COPIED, "SharedFunctionalGroupsSequence"), slide)
    options = options_for(str(original.file_meta.TransferSyntaxUID), str(original.PhotometricInterpretation),
                          int(original.BitsStored), source.side, source.side)
    per_side = frames_to_cover(SIDE, source.side)
    window = cut_window(source, origin, per_side)
    written = []
    for name, frames, planes in ((SINGLE_PLANE, window, 1),
                                 (Z_STACK, stack_frames(window, per_side, source.side, options), len(STACK))):
        target = folder / source_path(name)
        with written_atomically(target) as partial:
            instance(name, source, frames, planes).save_as(partial, enforce_file_format=True)
        with written_atomically(folder / rgb_path(name)) as partial:
            tile_pixels(frames, planes, per_side, source.side).tofile(partial)
        written.append(f"{target}: {planes} plane(s), {len(frames)} frames of {source.side} px, {target.stat().st_size} bytes")
    return written
