# Copyright (c) 2026 Aptix Bio
#
# RTM Testing_05
"""Candidate windows for the decode goldens: 9 x 9-frame windows near a slide's center, ranked by tissue.

DecodeGoldens_30 (GoldenRecipe_30.8). A frame's tissue is the share of its pixels darker than the glass, whose mean
channel is below GLASS. A window ranks by its least tissue frame, then by its mean, so a window
whose every frame is tissue ranks above one that holds glass; a tie ranks the larger column first,
then the larger row. The windows ranked have their center frames from `radius` frames before the
slide's center frame to `radius` - 1 after it on each axis, 2 x `radius` windows a side, and only
the frames they cover are decoded. Nine frames of 240
pixels cover the goldens' 2048-pixel window (make_sources.py).
"""

import math
from collections.abc import Mapping, Sequence
from dataclasses import dataclass
from pathlib import Path

from decode_goldens import RecipeError
from decode_goldens.dicom_frames import Frames
from decode_goldens.htj2k import decode_frame

# Frames on a side of a window.
WINDOW = 9
# A pixel whose mean channel is at or above this reads as glass.
GLASS = 220
DEFAULT_RADIUS = 12
# The windows the report lists, best first.
SHOWN = 5

Frame = tuple[int, int]


@dataclass(frozen=True, order=True)
class Window:
    """A window by its top-left frame, with the tissue of its least tissue frame and its mean.
    The field order is the ranking: least, then mean, then column, then row."""

    least: float
    mean: float
    x: int
    y: int


def _origins(center: int, radius: int) -> range:
    """The top-left frames, on one axis, of the windows whose center is from `radius` before `center`
    to `radius` - 1 after it."""
    return range(center - radius - WINDOW // 2, center + radius - WINDOW // 2)


def decode_square(center: Frame, radius: int, across: int, down: int) -> tuple[range, range]:
    """The columns and rows of the frames the ranked windows cover, in a grid `across` by `down`."""
    if radius < 1:
        raise RecipeError(f"radius {radius}: the windows are searched within a radius of at least 1 frame")
    origins_x = _origins(center[0], radius)
    origins_y = _origins(center[1], radius)
    columns = range(origins_x.start, origins_x.stop - 1 + WINDOW)
    rows = range(origins_y.start, origins_y.stop - 1 + WINDOW)
    if columns.start < 0 or rows.start < 0 or columns.stop > across or rows.stop > down:
        raise RecipeError(f"frames {columns.start}..{columns.stop - 1} across and {rows.start}..{rows.stop - 1} down, "
                          f"the windows within {radius} of center frame {center}, run past the {across} x {down}-frame grid")
    return columns, rows


def rank_windows(tissue: Mapping[Frame, float], center: Frame, radius: int) -> list[Window]:
    """Every window within `radius` of `center`, best first, from each frame's share of tissue."""
    windows = []
    for y in _origins(center[1], radius):
        for x in _origins(center[0], radius):
            covered = [(column, row) for row in range(y, y + WINDOW) for column in range(x, x + WINDOW)]
            missing = next((frame for frame in covered if frame not in tissue), None)
            if missing is not None:
                raise RecipeError(f"frame ({missing[0]}, {missing[1]}) has no share of tissue; the window at "
                                  f"({x}, {y}) covers it")
            shares = [tissue[frame] for frame in covered]
            windows.append(Window(min(shares), math.fsum(shares) / len(shares), x, y))
    return sorted(windows, reverse=True)


def distance(window: Window, center: Frame) -> int:
    """Frames from the window's center frame to `center`, along the axes."""
    return abs(window.x + WINDOW // 2 - center[0]) + abs(window.y + WINDOW // 2 - center[1])


def report(across: int, down: int, center: Frame, ranked: Sequence[Window]) -> list[str]:
    """The grid and the SHOWN best windows, one line each."""
    lines = [f"grid {across} x {down}, center frame ({center[0]}, {center[1]})"]
    for window in ranked[:SHOWN]:
        lines.append(f"  window at frame ({window.x}, {window.y}): least tissue {window.least:.2f}, "
                     f"mean {window.mean:.2f}, distance {distance(window, center)}")
    return lines


def tissue_share(frame: bytes, name: str) -> float:
    """The share of a JPEG 2000 or HTJ2K frame's pixels darker than the glass; `name` names the
    frame in the error."""
    pixels = decode_frame(frame, name)
    return float((pixels.mean(axis=2) < GLASS).mean())


def pick_window(slide: Path, radius: int) -> list[str]:
    """Ranks the windows of the slide at `slide`, plane 0, near its center frame; the report's lines."""
    frames = Frames.read(slide)
    across = frames.grid.across
    down = frames.grid.down
    center = (across // 2, down // 2)
    columns, rows = decode_square(center, radius, across, down)
    tissue = {(x, y): tissue_share(frames.frame(0, x, y), f"frame ({x}, {y})") for y in rows for x in columns}
    return report(across, down, center, rank_windows(tissue, center, radius))
