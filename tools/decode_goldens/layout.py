# RTM Testing_05
"""The decode goldens' set: its two sources and six encodes, by path under the set's folder.

DecodeGoldens_30 (GoldenRecipe_30.8). The one table of the set the recipe's steps share: make_sources writes the
sources, encode_goldens the encodes, and pins hashes all eight in the order
tests/decode_goldens.cmake pins them. tools/tests/test_golden_pins.py holds the table against that
file and against tests/encode_goldens_case.cmake, which repeats the encodes.
"""

from dataclasses import dataclass
from enum import StrEnum
from pathlib import PurePosixPath


class Encoding(StrEnum):
    """A tile encoding as the encoder's `-e` names it and its output file's name carries it."""

    JPEG = "jpeg"
    AV1 = "av1"


# The two sources: one focal plane, and the five-plane Z-stack made from the same window.
SINGLE_PLANE = "grid_8x8"
Z_STACK = "grid_8x8_z5"
SOURCES = (SINGLE_PLANE, Z_STACK)

_SOURCE_FOLDER = PurePosixPath("src")
_IRIS_FOLDER = PurePosixPath("iris")
# Each layer step's encodes in a folder of their own, so the two steps' files keep the encoder's
# output name: 2 gives an 8 x 8-tile slide four layers, 4 gives it three.
_STEP_FOLDERS = {2: _IRIS_FOLDER, 4: _IRIS_FOLDER / "step4"}


def source_path(name: str) -> PurePosixPath:
    """Where the source `name` sits in the set: src/<name>/<name>.dcm."""
    return _SOURCE_FOLDER / name / f"{name}.dcm"


def rgb_path(name: str) -> PurePosixPath:
    """Where the source `name`'s exact pixels sit in the set: src/<name>.rgb (not hosted)."""
    return _SOURCE_FOLDER / f"{name}.rgb"


@dataclass(frozen=True)
class Encode:
    """One golden: a source encoded at a layer step, the encoder's defaults otherwise."""

    source: str
    encoding: Encoding
    layer_step: int

    @property
    def folder(self) -> PurePosixPath:
        """The folder the encoder writes into."""
        return _STEP_FOLDERS[self.layer_step]

    @property
    def golden(self) -> PurePosixPath:
        """The file the encoder writes there: <source stem>.<encoding>.iris."""
        return self.folder / f"{self.source}.{self.encoding}.iris"


# The six goldens in the order tests/decode_goldens.cmake pins them: JPEG and AV1 of the single
# plane, AV1 of the stack (AV1 alone carries a tile's focal planes as one stream), at each step.
ENCODES = (
    Encode(SINGLE_PLANE, Encoding.JPEG, 2),
    Encode(SINGLE_PLANE, Encoding.AV1, 2),
    Encode(Z_STACK, Encoding.AV1, 2),
    Encode(SINGLE_PLANE, Encoding.JPEG, 4),
    Encode(SINGLE_PLANE, Encoding.AV1, 4),
    Encode(Z_STACK, Encoding.AV1, 4),
)


def golden_paths() -> list[PurePosixPath]:
    """Every hosted file of the set in its pinned order: the two sources, then the six encodes."""
    return [source_path(name) for name in SOURCES] + [encode.golden for encode in ENCODES]
