# Copyright (c) 2026 Aptix Bio
#
# RTM Testing_05
"""The download pins of a set of decode goldens: each file's size and SHA-256.

DecodeGoldens_30 (GoldenRecipe_30.8). Prints the entries of `DECODE_GOLDENS` in tests/decode_goldens.cmake,
`<path>|<bytes>|<SHA-256>`, one quoted line per file in the pinned order, so a regenerated set's
pins replace the old ones by a paste and a set made again can be compared with them by a diff.
"""

import hashlib
from dataclasses import dataclass
from pathlib import Path, PurePosixPath

from decode_goldens import RecipeError
from decode_goldens.layout import golden_paths

# Bytes read at a time while hashing, so a 30 MB source is never held whole.
_CHUNK = 1 << 20
# The indent of an entry inside tests/decode_goldens.cmake's set(DECODE_GOLDENS ...).
_INDENT = "    "


@dataclass(frozen=True)
class Pin:
    """One file of the set: its path under the set's folder, its size in bytes and its SHA-256."""

    path: PurePosixPath
    size: int
    sha256: str


def pin_line(pin: Pin) -> str:
    """The pin as tests/decode_goldens.cmake writes it."""
    return f'{_INDENT}"{pin.path}|{pin.size}|{pin.sha256}"'


def _sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as file:
        chunk = file.read(_CHUNK)
        while chunk:
            digest.update(chunk)
            chunk = file.read(_CHUNK)
    return digest.hexdigest()


def pins(folder: Path) -> list[Pin]:
    """The pins of the eight files of the set in `folder`, in the pinned order."""
    found = []
    for path in golden_paths():
        file = folder / path
        if not file.is_file():
            raise RecipeError(f"{file}: not found; the set in {folder} needs all of {[str(p) for p in golden_paths()]}")
        found.append(Pin(path, file.stat().st_size, _sha256(file)))
    return found
