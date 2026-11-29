# RTM Testing_05
"""The decode goldens' set: its two sources and six encodes, read from the CMake files that pin them.

DecodeGoldens_30 (GoldenRecipe_30.8). tests/decode_goldens.cmake lists the eight hosted files in
their pinned order (`DECODE_GOLDENS`), and tests/encode_goldens_case.cmake lists the six encodes the
tests repeat (`encodes`: golden, source, encoding, layer step). The recipe reads both, so the set has
one table, the tests' own: make_sources writes the sources, encode_goldens the encodes, and pins
hashes the eight in that order. The sources' names are kept here, since make_sources derives each
source's UIDs from its name; tools/tests/test_golden_pins.py holds the CMake files' paths against
them.
"""

import re
from dataclasses import dataclass
from enum import StrEnum
from functools import cache
from pathlib import Path, PurePosixPath

from decode_goldens import RecipeError

_ROOT = Path(__file__).resolve().parents[2]
DOWNLOAD_PINS = _ROOT / "tests" / "decode_goldens.cmake"
ENCODE_CASE = _ROOT / "tests" / "encode_goldens_case.cmake"
# A quoted entry of a CMake list.
_ENTRY = re.compile(r'"([^"]+)"')
# An entry of encode_goldens_case.cmake's `encodes`: golden|source|encoding|layer step.
_ENCODE_FIELDS = 4


class Encoding(StrEnum):
    """A tile encoding as the encoder's `-e` names it and its output file's name carries it."""

    JPEG = "jpeg"
    AV1 = "av1"


# The two sources: one focal plane, and the five-plane Z-stack made from the same window.
SINGLE_PLANE = "grid_8x8"
Z_STACK = "grid_8x8_z5"
SOURCES = (SINGLE_PLANE, Z_STACK)

_SOURCE_FOLDER = PurePosixPath("src")


def source_path(name: str) -> PurePosixPath:
    """Where the source `name` sits in the set: src/<name>/<name>.dcm."""
    return _SOURCE_FOLDER / name / f"{name}.dcm"


def rgb_path(name: str) -> PurePosixPath:
    """Where the source `name`'s exact pixels sit in the set: src/<name>.rgb (not hosted)."""
    return _SOURCE_FOLDER / f"{name}.rgb"


def cmake_list(path: Path, name: str) -> list[list[str]]:
    """The entries of `set(<name> ...)` in the CMake file at `path`, each split at `|`. No entry holds
    a parenthesis, so the list ends at the first one."""
    text = path.read_text(encoding="utf-8")
    opening = f"set({name}\n"
    start = text.find(opening)
    if start < 0:
        raise RecipeError(f"{path}: no set({name} ...) list")
    body = text[start + len(opening):]
    return [entry.split("|") for entry in _ENTRY.findall(body[:body.index(")")])]


@dataclass(frozen=True)
class Encode:
    """One golden: its path, the source it is encoded from, its encoding and its layer step, the
    encoder's defaults otherwise."""

    golden: PurePosixPath
    source: PurePosixPath
    encoding: Encoding
    layer_step: int

    @property
    def folder(self) -> PurePosixPath:
        """The folder the encoder writes the golden into, under the name it gives its output."""
        return self.golden.parent


@cache
def encodes() -> tuple[Encode, ...]:
    """The six goldens in the order tests/encode_goldens_case.cmake lists them: JPEG and AV1 of the
    single plane, AV1 of the stack (AV1 alone carries a tile's focal planes as one stream), at
    layer step 2, then at 4."""
    found = []
    for fields in cmake_list(ENCODE_CASE, "encodes"):
        if len(fields) != _ENCODE_FIELDS or fields[2] not in tuple(Encoding) or not fields[3].isdigit():
            raise RecipeError(f"{ENCODE_CASE}: the encode {'|'.join(fields)} is not golden|source|encoding|layer step "
                              f"with an encoding of {', '.join(Encoding)}")
        golden, source, encoding, step = fields
        found.append(Encode(PurePosixPath(golden), PurePosixPath(source), Encoding(encoding), int(step)))
    return tuple(found)


@cache
def golden_paths() -> tuple[PurePosixPath, ...]:
    """Every hosted file of the set in the order tests/decode_goldens.cmake pins them."""
    return tuple(PurePosixPath(fields[0]) for fields in cmake_list(DOWNLOAD_PINS, "DECODE_GOLDENS"))
