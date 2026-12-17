# Copyright (c) 2026 Aptix Bio
#
# RTM Testing_05
"""A DICOM whole-slide instance's encapsulated frames: read one at a time, and written whole.

DecodeGoldens_30 (GoldenRecipe_30.8). The window picker, the sources' cut and the converter read frames through the
instance's Extended Offset Table when it has one (each frame's 64-bit offset and length in the
Pixel Data), so a frame is found in constant time without walking the fragments before it. Every file
the recipe writes is written under a temporary name and renamed into place once complete, so an
interrupted step leaves no file that looks finished. pydicom is imported by the functions that
read or write, so the frame arithmetic imports with the standard library alone.
"""

from __future__ import annotations

from collections.abc import Iterable, Iterator
from contextlib import contextmanager
from dataclasses import dataclass
from pathlib import Path
from typing import TYPE_CHECKING, Protocol

from decode_goldens import RecipeError

if TYPE_CHECKING:
    from pydicom import Dataset, FileDataset

# A file being written is named <target>.partial until it is complete.
PARTIAL_SUFFIX = ".partial"
# Elements larger than this are read from the file when first used, so opening a slide of more
# than a gigabyte reads its attributes and leaves the pixel data on disk until a frame is asked for.
DEFER_SIZE = "1 KB"
# What a step reads of every tiled instance it opens.
TILED_ATTRIBUTES = ("Rows", "Columns", "TotalPixelMatrixColumns", "TotalPixelMatrixRows", "NumberOfFrames", "PixelData")


def read_dataset(path: Path, defer_size: str | None = None) -> FileDataset:
    """`path` read by pydicom, large elements left on disk past `defer_size`; a file pydicom cannot
    read fails naming it."""
    import pydicom
    from pydicom.errors import InvalidDicomError

    try:
        return pydicom.dcmread(path, defer_size=defer_size)
    except InvalidDicomError as error:
        raise RecipeError(f"{path}: not a DICOM file pydicom reads: {error}") from error


class Keywords(Protocol):
    """What `require` asks of a dataset: whether it holds an attribute, by its keyword."""

    def __contains__(self, keyword: str, /) -> bool: ...


def require(dataset: Keywords, keywords: Iterable[str], path: Path) -> None:
    """Fails naming `path` and each of `keywords` the dataset lacks."""
    missing = [keyword for keyword in keywords if keyword not in dataset]
    if missing:
        raise RecipeError(f"{path}: no {', '.join(missing)}; the recipe reads tiled whole-slide instances")


def frames_to_cover(pixels: int, frame_side: int) -> int:
    """Frames of `frame_side` pixels that cover `pixels`, the last one running past them."""
    return -(-pixels // frame_side)


@dataclass(frozen=True)
class FrameGrid:
    """A tiled instance's frames per focal plane, `across` by `down`, and its focal planes."""

    across: int
    down: int
    planes: int

    def index(self, plane: int, x: int, y: int) -> int:
        """The index of the frame at column `x` and row `y` of `plane`, in TILED_FULL order: every
        frame of a plane in row-major order, plane after plane."""
        if not (0 <= plane < self.planes and 0 <= x < self.across and 0 <= y < self.down):
            raise RecipeError(f"frame ({x}, {y}) of plane {plane} is outside the {self.across} x {self.down}-frame "
                              f"grid of {self.planes} plane(s)")
        return (plane * self.down + y) * self.across + x


def extended_offsets(dataset: Dataset) -> tuple[bytes, bytes] | None:
    """The instance's Extended Offset Table and its lengths as pydicom's frame readers take them, or
    None when it has none, and its frames are found from the Basic Offset Table or the fragments."""
    if not dataset.get("ExtendedOffsetTable"):
        return None
    return bytes(dataset.ExtendedOffsetTable), bytes(dataset.ExtendedOffsetTableLengths)


@dataclass(frozen=True)
class Frames:
    """An instance opened for reading its frames one at a time."""

    path: Path
    dataset: FileDataset
    grid: FrameGrid
    side: int
    count: int
    table: tuple[bytes, bytes] | None

    @classmethod
    def read(cls, path: Path) -> Frames:
        """Opens `path`, a tiled instance of square frames; its pixel data stays on disk until read."""
        dataset = read_dataset(path, DEFER_SIZE)
        require(dataset, TILED_ATTRIBUTES, path)
        rows = int(dataset.Rows)
        columns = int(dataset.Columns)
        if rows != columns:
            raise RecipeError(f"{path}: frames of {columns} x {rows} pixels; the recipe reads square frames")
        grid = FrameGrid(frames_to_cover(int(dataset.TotalPixelMatrixColumns), columns),
                         frames_to_cover(int(dataset.TotalPixelMatrixRows), rows),
                         int(dataset.get("TotalPixelMatrixFocalPlanes", 1)))
        return cls(path, dataset, grid, columns, int(dataset.NumberOfFrames), extended_offsets(dataset))

    def frame(self, plane: int, x: int, y: int) -> bytes:
        """The encapsulated bytes of the frame at column `x` and row `y` of `plane`, as stored."""
        from pydicom.encaps import get_frame

        return get_frame(self.dataset.PixelData, self.grid.index(plane, x, y), number_of_frames=self.count,
                         extended_offsets=self.table)


@contextmanager
def written_atomically(target: Path) -> Iterator[Path]:
    """Yields the temporary path to write `target` to, and renames it into place when the block
    completes; a block that raises leaves no file behind."""
    target.parent.mkdir(parents=True, exist_ok=True)
    partial = target.with_name(target.name + PARTIAL_SUFFIX)
    try:
        yield partial
        partial.replace(target)
    finally:
        partial.unlink(missing_ok=True)
