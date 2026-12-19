# Copyright (c) 2026 Aptix Bio
#
# RTM Testing_05
"""The decode goldens' recipe on the command line, one command per step (README.md gives the order):

  convert -s SOURCE... -o FOLDER [--syntax rpcl|plain] [--workers N]   JPEG 2000 Lossless DICOM to HTJ2K Lossless
  window  SLIDE [--radius N]                                           rank windows near the slide's center by tissue
  sources --slide SLIDE [--origin X Y] -o FOLDER                       cut the two sources into the set's folder
  encode  --encoder EXECUTABLE FOLDER                                  encode the six goldens with IrisSlideEncoder
  cipher  --encoder EXECUTABLE --clinical EXECUTABLE FOLDER            the two cipher goldens, with I2S and a test patient
  pins    FOLDER                                                       print the set's entries for tests/decode_goldens.cmake
  scores  FOLDER                                                       print the cipher goldens' scores for decode_goldens_pins.cmake

DecodeGoldens_30 (GoldenRecipe_30.8). Exit status 0 on success, 1 on a failure, its message on standard error, and 2
on a usage error. A convert whose every source is skipped fails, so a wrong folder does not pass for
a converted one. `convert`, `window` and `sources` need requirements.txt's libraries; `encode`
and `pins` need the standard library alone. Run the first three with the interpreter that has
them, isolated from the environment's paths (`python -I`); this script puts the folder holding
the `decode_goldens` package on sys.path itself, which -I leaves off.
"""

import argparse
import os
import sys
from collections.abc import Callable, Sequence
from pathlib import Path

_TOOLS = str(Path(__file__).resolve().parent.parent)
if _TOOLS not in sys.path:
    sys.path.insert(0, _TOOLS)

from decode_goldens import RecipeError  # noqa: E402
from decode_goldens.convert import SYNTAXES, Syntax, source_pairs, transcode  # noqa: E402
from decode_goldens.cipher_goldens import encode_cipher_goldens, score_lines  # noqa: E402
from decode_goldens.encode_goldens import encode_goldens  # noqa: E402
from decode_goldens.htj2k import Refused, RoundTripError  # noqa: E402
from decode_goldens.make_sources import DEFAULT_ORIGIN, make_sources  # noqa: E402
from decode_goldens.pick_window import DEFAULT_RADIUS, pick_window  # noqa: E402
from decode_goldens.pins import pin_line, pins  # noqa: E402

SUCCESS = 0
FAILURE = 1
USAGE = 2

Step = Callable[[argparse.Namespace], int]


def _report(lines: Sequence[str]) -> int:
    """Prints a step's lines; the step succeeded."""
    for line in lines:
        print(line, flush=True)
    return SUCCESS


def _convert(arguments: argparse.Namespace) -> int:
    sources = [Path(source) for source in arguments.source]
    syntax = Syntax(arguments.syntax)
    workers: int | None = arguments.workers
    pairs = source_pairs(sources, Path(arguments.output))
    if not pairs:
        print(f"no .dcm files in {' '.join(str(source) for source in sources)}", file=sys.stderr)
        return USAGE
    failed = 0
    refused = 0
    for number, (source, output) in enumerate(pairs, 1):
        label = f"[{number}/{len(pairs)}] {source}"
        if output.exists():
            print(f"{label}: exists, skipped", flush=True)
            continue
        try:
            print(f"{label}: {transcode(source, output, syntax, workers)}", flush=True)
        except Refused as reason:
            refused += 1
            print(f"{label}: skipped, {reason}", flush=True)
        except RoundTripError as error:
            failed += 1
            print(f"{label}: FAILED, {error}; nothing written", file=sys.stderr, flush=True)
    if refused == len(pairs):
        print(f"every source was skipped: each of the {len(pairs)} refused, its reason above", file=sys.stderr)
        return FAILURE
    return FAILURE if failed else SUCCESS


def _window(arguments: argparse.Namespace) -> int:
    return _report(pick_window(Path(arguments.slide), int(arguments.radius)))


def _sources(arguments: argparse.Namespace) -> int:
    origin = (int(arguments.origin[0]), int(arguments.origin[1]))
    return _report(make_sources(Path(arguments.slide), origin, Path(arguments.output)))


def _encode(arguments: argparse.Namespace) -> int:
    return _report(encode_goldens(Path(arguments.encoder), Path(arguments.folder)))


def _cipher(arguments: argparse.Namespace) -> int:
    return _report(encode_cipher_goldens(Path(arguments.encoder), Path(arguments.clinical), Path(arguments.folder)))


def _scores(arguments: argparse.Namespace) -> int:
    return _report(score_lines(Path(arguments.folder)))


def _pins(arguments: argparse.Namespace) -> int:
    return _report([pin_line(pin) for pin in pins(Path(arguments.folder))])


def _parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    steps = parser.add_subparsers(dest="command", required=True)

    convert = steps.add_parser("convert", help="JPEG 2000 Lossless DICOM to HTJ2K Lossless, bit-exact")
    convert.add_argument("-s", "--source", nargs="+", required=True, help=".dcm files or folders")
    convert.add_argument("-o", "--output", required=True, help="the folder the outputs are written under")
    convert.add_argument("--syntax", choices=[str(syntax) for syntax in SYNTAXES], default=str(Syntax.RPCL))
    convert.add_argument("--workers", type=int, default=os.cpu_count(), help="frames transcoded at once")
    convert.set_defaults(step=_convert)

    window = steps.add_parser("window", help="rank windows near the slide's center by tissue")
    window.add_argument("slide", help="a tiled DICOM instance with JPEG 2000 or HTJ2K frames")
    window.add_argument("--radius", type=int, default=DEFAULT_RADIUS, help="frames from the center, on each axis")
    window.set_defaults(step=_window)

    sources = steps.add_parser("sources", help="cut the two sources from the slide's window")
    sources.add_argument("--slide", required=True, help="the HTJ2K Lossless slide the window is cut from")
    sources.add_argument("--origin", type=int, nargs=2, default=DEFAULT_ORIGIN, metavar=("X", "Y"),
                         help="the window's top-left frame, column and row")
    sources.add_argument("-o", "--output", required=True, help="the set's folder; the sources go under its src/")
    sources.set_defaults(step=_sources)

    encode = steps.add_parser("encode", help="encode the six goldens with the built encoder")
    encode.add_argument("--encoder", required=True, help="the IrisSlideEncoder executable")
    encode.add_argument("folder", help="the set's folder, holding src/; the goldens go under its iris/")
    encode.set_defaults(step=_encode)

    cipher = steps.add_parser("cipher", help="the two cipher goldens, with the scanner's I2S pairs and a test patient")
    cipher.add_argument("--encoder", required=True, help="the IrisSlideEncoder executable")
    cipher.add_argument("--clinical", required=True, help="the IrisSlideClinical executable")
    cipher.add_argument("folder", help="the set's folder, holding src/; the goldens go under its cipher/")
    cipher.set_defaults(step=_cipher)

    scores = steps.add_parser("scores", help="print the cipher goldens' scores for tests/decode_goldens_pins.cmake")
    scores.add_argument("folder", help="the set's folder, holding cipher/ and its logs")
    scores.set_defaults(step=_scores)

    pins_step = steps.add_parser("pins", help="print the set's entries for tests/decode_goldens.cmake")
    pins_step.add_argument("folder", help="the set's folder")
    pins_step.set_defaults(step=_pins)
    return parser


def main(argv: Sequence[str] | None = None) -> int:
    arguments = _parser().parse_args(argv)
    step: Step = arguments.step
    try:
        return step(arguments)
    except (RecipeError, OSError) as error:
        print(f"{arguments.command}: {error}", file=sys.stderr)
    except ImportError as error:
        print(f"{arguments.command}: {error.name or error} is not installed; run this step with the interpreter "
              f"of a virtual environment holding tools/decode_goldens/requirements.txt (README.md)", file=sys.stderr)
    except Exception as error:  # the last handler at the boundary names the exception's type and step
        print(f"{arguments.command}: unexpected {type(error).__name__}: {error}", file=sys.stderr)
    return FAILURE


if __name__ == "__main__":
    sys.exit(main())
