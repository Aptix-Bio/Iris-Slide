# Copyright (c) 2026 Aptix Bio
#
# RTM Testing_05
"""DICOM whole-slide images from JPEG 2000 Lossless to HTJ2K Lossless, bit-exact.

DecodeGoldens_30 (GoldenRecipe_30.8). Each frame is decoded (OpenJPEG, through imagecodecs) and encoded again with
htj2k.py's lossless settings, which decode it once more and require the source frame's samples: a
frame that differs stops its file before anything is written. The output keeps every attribute and
the SOP Instance UID, since the pixels are unchanged; only the transfer syntax and the pixel data's
offset table change. The frames are written with an Extended Offset Table, so an output over 4 GiB
is valid.

A lossy source (JPEG 2000, 1.2.840.10008.1.2.4.91), or any other transfer syntax, is skipped with
its reason: the goldens' sources are lossless, and re-encoding lossy pixels losslessly would freeze
one decoder's rounding into them.

Every .dcm under the sources is written to the same path under the output folder, relative to the
sources' common parent. A file whose output exists is skipped, so an interrupted run resumes.
"""

import os
import time
from collections.abc import Sequence
from concurrent.futures import ThreadPoolExecutor
from enum import StrEnum
from functools import partial
from pathlib import Path

from decode_goldens.dicom_frames import extended_offsets, read_dataset, require, written_atomically
from decode_goldens.htj2k import Htj2kOptions, Refused, TransferSyntax, decode_frame, encode_lossless, options_for

# Bytes in a mebibyte, for the summary line.
_MIB = 2**20
# What the converter reads of a source besides its frames.
_CONVERTED_ATTRIBUTES = ("PhotometricInterpretation", "BitsStored", "Rows", "Columns", "PixelData")


class Syntax(StrEnum):
    """The HTJ2K syntax the converter writes, by its command-line name."""

    RPCL = "rpcl"
    PLAIN = "plain"


SYNTAXES = {Syntax.RPCL: TransferSyntax.HTJ2K_LOSSLESS_RPCL, Syntax.PLAIN: TransferSyntax.HTJ2K_LOSSLESS}


def source_pairs(sources: Sequence[Path], output: Path) -> list[tuple[Path, Path]]:
    """Each .dcm in `sources` (files, or folders searched recursively) with its path under `output`,
    relative to the sources' common parent, in path order."""
    files = set()
    for source in sources:
        candidates = source.rglob("*.dcm") if source.is_dir() else [source]
        files |= {path.resolve() for path in candidates if path.suffix == ".dcm"}
    if not files:
        return []
    root = Path(os.path.commonpath([source.resolve().parent for source in sources]))
    return [(path, output / path.relative_to(root)) for path in sorted(files)]


def _transcode_frame(options: Htj2kOptions, numbered: tuple[int, bytes]) -> bytes:
    index, source = numbered
    name = f"frame {index}"
    return encode_lossless(decode_frame(source, name), options, name)


def transcode(source: Path, output: Path, syntax: Syntax, workers: int | None) -> str:
    """Transcodes `source` into `output`; its summary line. Raises Refused for a source it skips."""
    from pydicom.encaps import encapsulate_extended, generate_frames
    from pydicom.uid import UID

    dataset = read_dataset(source)
    require(dataset.file_meta, ("TransferSyntaxUID",), source)
    source_syntax = str(dataset.file_meta.TransferSyntaxUID)
    if source_syntax != TransferSyntax.JPEG_2000_LOSSLESS:
        raise Refused(f"{source_syntax} ({dataset.file_meta.TransferSyntaxUID.name}); only "
                      f"{TransferSyntax.JPEG_2000_LOSSLESS} is transcoded bit-exactly")
    require(dataset, _CONVERTED_ATTRIBUTES, source)
    options = options_for(SYNTAXES[syntax], str(dataset.PhotometricInterpretation), int(dataset.BitsStored),
                          int(dataset.Rows), int(dataset.Columns))

    frame_count = int(dataset.get("NumberOfFrames", 1))
    sources = generate_frames(dataset.PixelData, number_of_frames=frame_count, extended_offsets=extended_offsets(dataset))
    started = time.monotonic()
    # Every frame is held until the file is written: pydicom writes the Extended Offset Table, which
    # needs every frame's length, ahead of the frames (5.8 GB at its peak on the goldens' slide).
    with ThreadPoolExecutor(max_workers=workers) as pool:
        frames = list(pool.map(partial(_transcode_frame, options), enumerate(sources)))

    source_bytes = len(dataset.PixelData)
    dataset.PixelData, dataset.ExtendedOffsetTable, dataset.ExtendedOffsetTableLengths = encapsulate_extended(frames)
    dataset["PixelData"].VR = "OB"
    dataset.file_meta.TransferSyntaxUID = UID(str(SYNTAXES[syntax]))
    with written_atomically(output) as partial_output:
        dataset.save_as(partial_output, enforce_file_format=True)

    output_bytes = sum(len(frame) for frame in frames)
    return (f"{frame_count} frames identical after the round trip; pixel data {source_bytes / _MIB:.1f} MiB "
            f"-> {output_bytes / _MIB:.1f} MiB ({output_bytes / source_bytes:.3f}x), {time.monotonic() - started:.0f} s")
