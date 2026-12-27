# Copyright (c) 2026 Aptix Bio
#
# RTM Testing_05
"""The six goldens encoded from the set's sources by a built IrisSlideEncoder.

DecodeGoldens_30 (GoldenRecipe_30.8). Each encode is the encoder's command line with the source, the output folder,
the encoding, the quality (GOLDEN_QUALITY, 90), the layer step and the CPU tier, and its defaults otherwise (JPEG 4:2:2, AV1 4:2:0,
effort 0, every core): a file does not depend on its worker count (ARCHITECTURE D24), and the
goldens are the encode of one build and CPU path (tests/decode_goldens_pins.cmake). A golden left
from an earlier run is removed first, as tests/encode_goldens_case.cmake does, so a failed encode
cannot leave an earlier file looking like this run's.
"""

import subprocess
from pathlib import Path

from decode_goldens import RecipeError
from decode_goldens.layout import GOLDEN_QUALITY, Encode, encodes

# The longest one encode may take, in seconds: the four AV1 goldens take about 27 s of one core
# together (ARCHITECTURE D27), so this bounds a stalled encoder without cutting a slow one.
ENCODE_TIMEOUT_S = 600


def encoder_arguments(executable: Path, folder: Path, encode: Encode) -> list[str]:
    """The command line that writes `encode`'s golden from its source, both under the set's `folder`."""
    return [
        str(executable),
        "-s", str(folder / encode.source),
        "-o", str(folder / encode.folder),
        "-e", str(encode.encoding),
        "-q", str(GOLDEN_QUALITY),
        "--layer-step", str(encode.layer_step),
        "--model", "none",   # the goldens carry no cipher: their bytes are the tiles' alone, as pinned
        "--tier", "cpu",     # as tests/encode_goldens_case.cmake: a GPU, where the build finds one, writes other AV1 bytes
    ]


def encode_goldens(executable: Path, folder: Path) -> list[str]:
    """Encodes the six goldens into `folder` with the encoder at `executable`; one line per golden."""
    if not executable.is_file():
        raise RecipeError(f"{executable}: no encoder there; build the IrisSlideEncoder target first")
    written = []
    for encode in encodes():
        target = folder / encode.golden
        target.unlink(missing_ok=True)
        target.parent.mkdir(parents=True, exist_ok=True)
        arguments = encoder_arguments(executable, folder, encode)
        try:
            done = subprocess.run(arguments, capture_output=True, text=True, check=False, timeout=ENCODE_TIMEOUT_S)
        except subprocess.TimeoutExpired as error:
            raise RecipeError(f"{encode.golden}: the encoder ran past {ENCODE_TIMEOUT_S} s: {arguments}") from error
        if done.returncode != 0:
            raise RecipeError(f"{encode.golden}: the encoder exited {done.returncode}: {arguments}\n"
                              f"{done.stdout}{done.stderr}")
        if not target.is_file():
            raise RecipeError(f"{encode.golden}: the encoder exited 0 and wrote no {target}: {arguments}")
        written.append(f"{target}: {target.stat().st_size} bytes")
    return written
