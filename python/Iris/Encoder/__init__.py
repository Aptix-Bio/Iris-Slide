# Copyright (c) 2025 Iris Developers, 2026 Aptix Bio
#
"""Iris.Encoder: encode a whole-slide image as an Iris slide (.iris).

The encoder reads a DICOM whole-slide instance (JPEG, JPEG 2000 or HTJ2K frames), derives every
lower layer by a 2x bicubic reduction and writes <source stem>.jpeg.iris. Every failure raises
RuntimeError naming what failed.
"""
from __future__ import annotations

import os
import sys
import time

from .. import iris_core  # registers the shared types first
from .encoder import (EncoderState, EncoderProgress, Encoder, create_encoder, dispatch_encoder,
                      encoder_progress, interrupt_encoder, encoder_output_name)

__all__ = ["encode_slide_file", "EncoderState", "EncoderProgress", "Encoder", "create_encoder",
           "dispatch_encoder", "encoder_progress", "interrupt_encoder", "encoder_output_name"]

_POLL_SECONDS = 0.5


def encode_slide_file(source: str, outdir: str = "", quality: int | None = None, subsampling: str | None = None,
                      layer_step: int | None = None, memory_budget: int | None = None,
                      concurrency: int | None = None, i2s_attributes: dict[str, str] | None = None,
                      i2s_version: int = 0, show_progress: bool = True, encoding: str | None = None,
                      effort: int | None = None, model: str | None = None, codebook_entries: int | None = None,
                      codebook_lambda: float | None = None, samples: int | None = None,
                      validate: bool | None = None, precision: str | None = None, ssim: bool | None = None,
                      tier: str | None = None, write_order: str | None = None) -> str:
    """Encode source as an Iris slide in outdir (default: the source's folder); returns the file written.

    encoding is the tile encoding, 'av1' (the encoder's default, at quality 80) or 'jpeg'; an AV1 slide's tiles are
    4:2:0 alone, the subsampling it takes when none is named. effort is how hard the encoder works on each AV1 tile,
    0 (fastest, the default) to 6 (the slowest, usually the smallest at the same quality).

    model is the slide's model, trained on the slide's own tiles and written with a codebook of
    corrections in its CIPHER block: 'reference' (Iris Slide's reference model, the default) or 'none'.
    codebook_entries (0 for the model alone), codebook_lambda (its rate weight) and samples (the
    tissue tiles trained on) take the encoder's defaults, 16, 10 and 576, when left as None. validate
    runs the trained model through ONNX Runtime before it is embedded, in a build configured with
    IRIS_SLIDE_ONNX_RUNTIME=ON (refused otherwise). A trainer of the caller's own is C++'s for now: the
    encoder calls a model's inference on all its workers at once, which a Python callable would
    serialize on the interpreter lock. precision is the reference model's arithmetic, 'uint8',
    quantized as the Iris File Extension's contract allows, whose integer inference gives the same slide
    on every machine, or 'fp16', the reference model's alone, refused with any other; left as None it is fp16. A cipher
    with the reference
    model needs a build with ONNX Runtime, which runs its inference. ssim scores the finest layer's SSIM through
    ONNX Runtime and writes it in the encode's log beside the PSNR, which is always scored; off by default, and
    refused in a build without ONNX Runtime.

    tier is where the slide's one-plane AV1 tiles are made: 'first', the fastest the build carries that starts (the
    default), or 'parent', 'vulkan' or 'cpu'; one the build does not carry, or one that does not apply to the encode,
    is refused by name. write_order is the tiles' order in the file: 'row' (the default), the same bytes every run, or
    'completion', each tile as it is made.

    An option left as None takes the encoder's own default (create_encoder's), so the defaults are
    written once, in the core.

    i2s_attributes are the slide's Iris Interoperability Specification (I2S) attributes as key and
    value text, written as its METADATA_I2S attributes. i2s_version is the I2S version they conform
    to, as IFE's 16-bit ATTRIBUTES.VERSION holds it: major << 8 | minor, so I2S 0.1 is 1. It is
    required with i2s_attributes; 0, an unversioned claim, is refused.
    """
    given = {"encoding": encoding, "quality": quality, "subsampling": subsampling, "layer_step": layer_step, "effort": effort,
             "memory_budget": memory_budget, "concurrency": concurrency, "model": model,
             "codebook_entries": codebook_entries, "codebook_lambda": codebook_lambda, "samples": samples,
             "validate": validate, "precision": precision, "ssim": ssim, "tier": tier, "write_order": write_order}
    options = {name: value for name, value in given.items() if value is not None}
    encoder = create_encoder(source, outdir or os.path.dirname(os.path.abspath(source)),
                             i2s_attributes=i2s_attributes or {}, i2s_version=i2s_version, **options)
    dispatch_encoder(encoder)
    try:
        progress = encoder_progress(encoder)
        while progress.state == EncoderState.ACTIVE:
            if show_progress:
                print(f"\r{progress.fraction * 100:5.1f}%", end="", file=sys.stdout, flush=True)
            time.sleep(_POLL_SECONDS)
            progress = encoder_progress(encoder)
    except KeyboardInterrupt:
        interrupt_encoder(encoder)
        raise
    if show_progress:
        print(file=sys.stdout)
    if progress.state != EncoderState.DONE:
        raise RuntimeError(f"the encode did not complete ({progress.state.name}): {progress.error}")
    return progress.file
