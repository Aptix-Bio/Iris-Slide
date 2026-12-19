# Copyright (c) 2026 Aptix Bio
#
# RTM Testing_05
"""tools/decode_goldens: the command line's exit statuses and messages, the encode step against
stand-in encoders, and each failure of a DICOM file or a codec named.

DecodeGoldens_30 (GoldenRecipe_30.8; RTM Testing_05). Every case runs with the standard library
alone, as CI's bare interpreter runs it: the encoder is a short script, and where a step imports
pydicom or imagecodecs a stand-in module takes its place in sys.modules, so the failure paths run
without the recipe's libraries.
Run: python3 -m unittest discover -s tools/tests
"""

import contextlib
import io
import os
import re
import stat
import sys
import tempfile
import types
import unittest
from collections.abc import Iterator, Sequence
from pathlib import Path
from typing import NoReturn
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))

from decode_goldens import RecipeError, recipe  # noqa: E402
from decode_goldens import encode_goldens as encode_step  # noqa: E402
from decode_goldens.dicom_frames import read_dataset, require  # noqa: E402
from decode_goldens.htj2k import Htj2kOptions, Refused, decode_frame, encode_lossless  # noqa: E402
from decode_goldens.layout import encodes  # noqa: E402
from decode_goldens.pick_window import tissue_share  # noqa: E402

_OPTIONS = Htj2kOptions(rgb=True, bits_stored=8, rpcl_resolutions=3)


def _run(argv: Sequence[str]) -> tuple[int, str]:
    """The command line's exit status for `argv`, and what it wrote to standard error."""
    errors = io.StringIO()
    with contextlib.redirect_stderr(errors), contextlib.redirect_stdout(io.StringIO()):
        status = recipe.main(argv)
    return status, errors.getvalue()


class _Raises:
    """A function that raises `error` whatever it is passed, in place of a library's or a step's."""

    def __init__(self, error: Exception) -> None:
        self.error = error

    def __call__(self, *_arguments: object, **_options: object) -> NoReturn:
        raise self.error


def _stand_in(name: str, **attributes: object) -> types.ModuleType:
    """A module named `name` holding `attributes`, to put in sys.modules in place of a library."""
    module = types.ModuleType(name)
    for attribute, value in attributes.items():
        setattr(module, attribute, value)
    return module


class CommandLine(unittest.TestCase):
    def setUp(self) -> None:
        self._folder = tempfile.TemporaryDirectory()
        self.folder = Path(self._folder.name)

    def tearDown(self) -> None:
        self._folder.cleanup()

    def test_a_missing_library_fails_naming_it_and_the_requirements(self) -> None:
        with mock.patch.dict(sys.modules, {"pydicom": None}):
            status, errors = _run(["window", str(self.folder / "slide.dcm")])
        self.assertEqual(status, recipe.FAILURE)
        self.assertIn("pydicom", errors)
        self.assertIn("requirements.txt", errors)

    def test_every_source_refused_fails(self) -> None:
        for name in ("a.dcm", "b.dcm"):
            (self.folder / name).write_bytes(b"")
        with mock.patch.object(recipe, "transcode", _Raises(Refused("lossy JPEG 2000"))):
            status, errors = _run(["convert", "-s", str(self.folder), "-o", str(self.folder / "out")])
        self.assertEqual(status, recipe.FAILURE)
        self.assertIn("every source was skipped", errors)

    def test_a_source_converted_beside_a_refused_one_succeeds(self) -> None:
        for name in ("a.dcm", "b.dcm"):
            (self.folder / name).write_bytes(b"")
        outcomes: Iterator[Exception | str] = iter([Refused("lossy JPEG 2000"), "81 frames identical"])

        def transcode(*_arguments: object) -> str:
            outcome = next(outcomes)
            if isinstance(outcome, Exception):
                raise outcome
            return outcome

        with mock.patch.object(recipe, "transcode", transcode):
            status, errors = _run(["convert", "-s", str(self.folder), "-o", str(self.folder / "out")])
        self.assertEqual(status, recipe.SUCCESS, errors)

    def test_an_unexpected_exception_fails_naming_its_type_and_step(self) -> None:
        with mock.patch.object(recipe, "pins", _Raises(ValueError("an odd value"))):
            status, errors = _run(["pins", str(self.folder)])
        self.assertEqual(status, recipe.FAILURE)
        self.assertRegex(errors, r"pins: .*ValueError.*an odd value")

    def test_a_set_missing_a_file_fails_naming_it(self) -> None:
        status, errors = _run(["pins", str(self.folder)])
        self.assertEqual(status, recipe.FAILURE)
        self.assertIn(str(self.folder / encodes()[0].source), errors)

    def test_a_usage_error_exits_2(self) -> None:
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as raised:
            recipe.main(["encode"])
        self.assertEqual(raised.exception.code, recipe.USAGE)


@unittest.skipUnless(os.name == "posix", "the stand-in encoders are scripts run by their #! line")
class EncodeStep(unittest.TestCase):
    """The encode step against scripts that stand in for IrisSlideEncoder."""

    # Writes <-o>/<stem of -s>.<-e>.iris holding its arguments, as the encoder names its output.
    _WRITES = (
        "import sys\n"
        "a = sys.argv[1:]\n"
        "source, folder, encoding = a[a.index('-s') + 1], a[a.index('-o') + 1], a[a.index('-e') + 1]\n"
        "stem = source.rsplit('/', 1)[-1].rsplit('.', 1)[0]\n"
        "open(f'{folder}/{stem}.{encoding}.iris', 'w').write(' '.join(a))\n"
    )

    def setUp(self) -> None:
        self._folder = tempfile.TemporaryDirectory()
        self.folder = Path(self._folder.name)
        for encode in encodes():
            source = self.folder / encode.source
            source.parent.mkdir(parents=True, exist_ok=True)
            source.write_bytes(b"")

    def tearDown(self) -> None:
        self._folder.cleanup()

    def _encoder(self, body: str) -> Path:
        script = self.folder / "encoder"
        script.write_text(f"#!{sys.executable}\n{body}", encoding="utf-8")
        script.chmod(script.stat().st_mode | stat.S_IXUSR)
        return script

    def test_each_golden_is_encoded_from_its_source_and_reported(self) -> None:
        lines = encode_step.encode_goldens(self._encoder(self._WRITES), self.folder)
        self.assertEqual(len(lines), len(encodes()))
        for encode, line in zip(encodes(), lines, strict=True):
            with self.subTest(golden=str(encode.golden)):
                target = self.folder / encode.golden
                self.assertTrue(line.startswith(f"{target}: "), line)
                self.assertIn(f"--layer-step {encode.layer_step}", target.read_text(encoding="utf-8"))

    def test_an_encoder_that_writes_nothing_fails_and_leaves_no_earlier_golden(self) -> None:
        stale = self.folder / encodes()[0].golden
        stale.parent.mkdir(parents=True, exist_ok=True)
        stale.write_bytes(b"an earlier run's golden")
        with self.assertRaisesRegex(RecipeError, "wrote no"):
            encode_step.encode_goldens(self._encoder("pass\n"), self.folder)
        self.assertFalse(stale.exists())

    def test_a_failing_encoder_fails_with_its_status_and_output(self) -> None:
        body = "import sys\nprint('the source has no tiles', file=sys.stderr)\nsys.exit(3)\n"
        with self.assertRaisesRegex(RecipeError, r"exited 3(.|\n)*the source has no tiles"):
            encode_step.encode_goldens(self._encoder(body), self.folder)

    def test_an_encoder_past_its_time_fails_naming_the_limit(self) -> None:
        with mock.patch.object(encode_step, "ENCODE_TIMEOUT_S", 0.2), \
                self.assertRaisesRegex(RecipeError, r"ran past 0\.2 s"):
            encode_step.encode_goldens(self._encoder("import time\ntime.sleep(10)\n"), self.folder)

    def test_a_missing_encoder_fails_naming_it(self) -> None:
        missing = self.folder / "no-encoder"
        with self.assertRaisesRegex(RecipeError, re.escape(str(missing))):
            encode_step.encode_goldens(missing, self.folder)


class NamedFailures(unittest.TestCase):
    def test_a_file_pydicom_cannot_read_fails_naming_it(self) -> None:
        class InvalidDicomError(Exception):
            pass

        errors = _stand_in("pydicom.errors", InvalidDicomError=InvalidDicomError)
        pydicom = _stand_in("pydicom", errors=errors, dcmread=_Raises(InvalidDicomError("no DICM prefix")))
        with mock.patch.dict(sys.modules, {"pydicom": pydicom, "pydicom.errors": errors}), \
                self.assertRaisesRegex(RecipeError, r"slide\.dcm: .*no DICM prefix"):
            read_dataset(Path("slide.dcm"))

    def test_an_instance_lacking_attributes_fails_naming_each_and_the_file(self) -> None:
        with self.assertRaisesRegex(RecipeError, r"slide\.dcm: no Columns, PixelData;"):
            require({"Rows"}, ("Rows", "Columns", "PixelData"), Path("slide.dcm"))
        require({"Rows", "Columns"}, ("Rows", "Columns"), Path("slide.dcm"))

    def test_a_frame_the_codec_cannot_decode_fails_naming_it(self) -> None:
        codec = _stand_in("imagecodecs", jpeg2k_decode=_Raises(RuntimeError("codestream error")))
        with mock.patch.dict(sys.modules, {"imagecodecs": codec}):
            with self.assertRaisesRegex(RecipeError, r"frame \(3, 4\): .*codestream error"):
                decode_frame(b"\xff\x4f", "frame (3, 4)")
            with self.assertRaisesRegex(RecipeError, r"frame \(5, 6\): .*codestream error"):
                tissue_share(b"\xff\x4f", "frame (5, 6)")

    def test_a_frame_the_codec_cannot_encode_fails_naming_it(self) -> None:
        codec = _stand_in("imagecodecs", htj2k_encode=_Raises(RuntimeError("bad component count")))
        with mock.patch.dict(sys.modules, {"imagecodecs": codec}), \
                self.assertRaisesRegex(RecipeError, r"plane 1, frame \(0, 2\): .*bad component count"):
            encode_lossless(object(), _OPTIONS, "plane 1, frame (0, 2)")  # type: ignore[arg-type]


if __name__ == "__main__":
    unittest.main()
