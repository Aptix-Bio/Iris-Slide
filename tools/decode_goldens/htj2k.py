# Copyright (c) 2026 Aptix Bio
#
# RTM Testing_05
"""Lossless HTJ2K frames, as the converter and the sources' Z-stack write them.

DecodeGoldens_30 (GoldenRecipe_30.8). One set of settings serves both: OpenJPH's reversible 5/3 wavelet (through
imagecodecs), the color transform the source's PhotometricInterpretation signals, the source's
bits, and under the RPCL syntax its progression order, TLM markers and a lowest resolution of at
most 64 pixels on each side (DICOM PS3.5 10.18). Every frame is decoded again after it is encoded
and must equal its pixels, so a frame that would not round-trip stops the step before anything is
written.
"""

from __future__ import annotations

import math
from collections.abc import Mapping
from dataclasses import dataclass
from enum import StrEnum
from typing import TYPE_CHECKING, Final

from decode_goldens import RecipeError

if TYPE_CHECKING:
    import numpy as np
    from numpy.typing import NDArray


class TransferSyntax(StrEnum):
    """The transfer syntaxes the recipe reads and writes (DICOM PS3.6 Table A-1)."""

    JPEG_2000_LOSSLESS = "1.2.840.10008.1.2.4.90"
    HTJ2K_LOSSLESS = "1.2.840.10008.1.2.4.201"
    HTJ2K_LOSSLESS_RPCL = "1.2.840.10008.1.2.4.202"


# PS3.5 10.18: the RPCL syntax's lowest resolution is at most this many pixels on each side.
RPCL_LOWEST_RESOLUTION = 64
_RPCL = "RPCL"
# PS3.5 8.2.14: a reversible multi-component transform is signalled as YBR_RCT; without one the
# components are stored as RGB, or as a single monochrome plane, which takes no transform.
COLOR_TRANSFORM: Final[Mapping[str, bool | None]] = {
    "YBR_RCT": True,
    "RGB": False,
    "MONOCHROME1": None,
    "MONOCHROME2": None,
}


class Refused(RecipeError):
    """A source the recipe does not transcode, with the reason."""


class RoundTripError(RecipeError):
    """A frame whose HTJ2K encode does not decode to its pixels."""


@dataclass(frozen=True)
class Htj2kOptions:
    """How a frame is encoded: the color transform (None for one plane), the bits per sample, and
    under the RPCL syntax the resolutions to encode (None under the plain syntax)."""

    rgb: bool | None
    bits_stored: int
    rpcl_resolutions: int | None


def resolutions_for(rows: int, columns: int) -> int:
    """Resolution levels whose lowest is at most RPCL_LOWEST_RESOLUTION on each side."""
    return math.ceil(math.log2(max(rows, columns, RPCL_LOWEST_RESOLUTION) / RPCL_LOWEST_RESOLUTION)) + 1


def options_for(syntax: str, photometric: str, bits_stored: int, rows: int, columns: int) -> Htj2kOptions:
    """The options for frames of `rows` x `columns` pixels written under the transfer syntax `syntax`."""
    if syntax not in (TransferSyntax.HTJ2K_LOSSLESS, TransferSyntax.HTJ2K_LOSSLESS_RPCL):
        raise Refused(f"transfer syntax {syntax}; HTJ2K frames are written as {TransferSyntax.HTJ2K_LOSSLESS} "
                      f"or {TransferSyntax.HTJ2K_LOSSLESS_RPCL}")
    if photometric not in COLOR_TRANSFORM:
        raise Refused(f"PhotometricInterpretation {photometric} has no lossless HTJ2K form; "
                      f"the recipe reads {', '.join(COLOR_TRANSFORM)}")
    resolutions = resolutions_for(rows, columns) if syntax == TransferSyntax.HTJ2K_LOSSLESS_RPCL else None
    return Htj2kOptions(COLOR_TRANSFORM[photometric], bits_stored, resolutions)


def decode_frame(frame: bytes, name: str) -> NDArray[np.uint8]:
    """A JPEG 2000 or HTJ2K frame's pixels, by OpenJPEG through imagecodecs; `name` names the frame
    in the error."""
    import imagecodecs

    try:
        pixels: NDArray[np.uint8] = imagecodecs.jpeg2k_decode(frame)
    except RuntimeError as error:  # imagecodecs' Jpeg2kError
        raise RecipeError(f"{name}: OpenJPEG cannot decode it: {error}") from error
    return pixels


def encode_lossless(pixels: NDArray[np.uint8], options: Htj2kOptions, frame: str) -> bytes:
    """`pixels` encoded as HTJ2K under `options`, checked to decode to the same samples; `frame`
    names it in the error."""
    import imagecodecs

    rpcl = options.rpcl_resolutions is not None
    try:
        encoded = bytes(imagecodecs.htj2k_encode(pixels, reversible=True, rgb=options.rgb,
                                                 bitspersample=options.bits_stored, prog_order=_RPCL if rpcl else None,
                                                 tlm=True if rpcl else None, resolutions=options.rpcl_resolutions))
        decoded = imagecodecs.htj2k_decode(encoded)
    except RuntimeError as error:  # imagecodecs' Htj2kError
        raise RecipeError(f"{frame}: OpenJPH cannot encode it losslessly: {error}") from error
    import numpy as np  # needed only for the comparison, so a codec failure is named first

    if not np.array_equal(decoded, pixels):
        raise RoundTripError(f"{frame}: its HTJ2K encode does not decode to its pixels")
    return encoded
