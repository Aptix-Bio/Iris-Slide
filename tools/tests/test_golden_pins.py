# Copyright (c) 2026 Aptix Bio
#
# RTM Testing_05
"""tools/decode_goldens: the set's layout, the encode step's command lines and the pins step.

DecodeGoldens_30 (GoldenRecipe_30.8; RTM Testing_05). The recipe reads the set from the two files
that list it, tests/decode_goldens.cmake (the download pins) and tests/encode_goldens_case.cmake
(the encodes the tests repeat); the two are held against each other and against the sources' names
make_sources writes. The pins step is run over a
temporary folder of small files. Every module of the recipe is imported with no site-packages at
all, since the tools' tests run on CI's bare interpreter and the codecs are imported only by the
functions that use them.
Run: python3 -m unittest discover -s tools/tests
"""

import hashlib
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path, PurePosixPath

_ROOT = Path(__file__).resolve().parents[2]
_TOOLS = _ROOT / "tools"
sys.path.insert(0, str(_TOOLS))

from decode_goldens import RecipeError  # noqa: E402
from decode_goldens.encode_goldens import encoder_arguments  # noqa: E402
from decode_goldens.layout import SOURCES, Encoding, cmake_list, encodes, golden_paths, source_path  # noqa: E402
from decode_goldens.pins import Pin, pin_line, pins  # noqa: E402

_MODULES = ("decode_goldens", "decode_goldens.layout", "decode_goldens.htj2k", "decode_goldens.dicom_frames",
            "decode_goldens.convert", "decode_goldens.pick_window", "decode_goldens.make_sources",
            "decode_goldens.encode_goldens", "decode_goldens.cipher_goldens", "decode_goldens.pins", "decode_goldens.recipe")
_CODECS = ("pydicom", "imagecodecs", "numpy", "PIL")


class Layout(unittest.TestCase):
    def test_the_six_encodes_follow_the_sources_and_the_pixels_in_their_order(self) -> None:
        # The whole order, the cipher goldens last, is test_golden_cipher.py's.
        encoded = tuple(encode.golden for encode in encodes())
        self.assertEqual(golden_paths()[len(SOURCES) + 1:len(SOURCES) + 1 + len(encoded)], encoded)

    def test_each_encode_reads_one_of_the_sources(self) -> None:
        sources = {source_path(name) for name in SOURCES}
        for encode in encodes():
            with self.subTest(golden=str(encode.golden)):
                self.assertIn(encode.source, sources)

    def test_each_golden_is_named_as_the_encoder_names_its_output(self) -> None:
        # The encoder writes <source stem>.<encoding>.iris into the folder it is given.
        for encode in encodes():
            with self.subTest(golden=str(encode.golden)):
                self.assertEqual(encode.golden.name, f"{encode.source.stem}.{encode.encoding}.iris")

    def test_a_list_the_file_lacks_fails_naming_it(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "pins.cmake"
            path.write_text('set(OTHER\n    "a|1")\n', encoding="utf-8")
            with self.assertRaisesRegex(RecipeError, r"no set\(DECODE_GOLDENS \.\.\.\) list"):
                cmake_list(path, "DECODE_GOLDENS")
            self.assertEqual(cmake_list(path, "OTHER"), [["a", "1"]])


class EncoderArguments(unittest.TestCase):
    def test_each_encode_is_one_argument_list(self) -> None:
        folder = Path("set")
        step4 = next(encode for encode in encodes() if encode.layer_step == 4 and encode.encoding is Encoding.AV1)
        self.assertEqual(encoder_arguments(Path("bin") / "IrisSlideEncoder", folder, step4), [
            str(Path("bin") / "IrisSlideEncoder"),
            "-s", str(folder / "src" / "grid_8x8" / "grid_8x8.dcm"),
            "-o", str(folder / "iris" / "step4"),
            "-e", "av1",
            "-q", "90",
            "--layer-step", "4",
            "--model", "none", "--tier", "cpu",
        ])


class Pins(unittest.TestCase):
    def setUp(self) -> None:
        self._folder = tempfile.TemporaryDirectory()
        self.folder = Path(self._folder.name)
        for index, path in enumerate(golden_paths()):
            target = self.folder / path
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(bytes([index]) * (index + 1))

    def tearDown(self) -> None:
        self._folder.cleanup()

    def test_a_pin_is_the_line_decode_goldens_cmake_holds(self) -> None:
        digest = "a781e1350af2e985b3f8113ae0630e11d7a417ceca2948e5eba1f1e912b4207e"
        pin = Pin(PurePosixPath("src/grid_8x8/grid_8x8.dcm"), 8789764, digest)
        self.assertEqual(pin_line(pin), f'    "src/grid_8x8/grid_8x8.dcm|8789764|{digest}"')

    def test_every_file_of_the_set_is_pinned_by_size_and_sha256_in_order(self) -> None:
        found = pins(self.folder)
        self.assertEqual(tuple(pin.path for pin in found), golden_paths())
        for index, pin in enumerate(found):
            with self.subTest(path=str(pin.path)):
                content = bytes([index]) * (index + 1)
                self.assertEqual(pin.size, len(content))
                self.assertEqual(pin.sha256, hashlib.sha256(content).hexdigest())

    def test_a_missing_file_fails_naming_it(self) -> None:
        missing = golden_paths()[3]
        (self.folder / missing).unlink()
        with self.assertRaisesRegex(RecipeError, re.escape(str(self.folder / missing))):
            pins(self.folder)


class StandardLibraryAlone(unittest.TestCase):
    def test_every_module_imports_with_no_site_packages(self) -> None:
        # -S leaves out site-packages, so a codec imported at module level fails the import.
        code = (f"import sys; sys.path.insert(0, {str(_TOOLS)!r})\n"
                f"for name in {_MODULES!r}: __import__(name)\n"
                f"loaded = sorted(set({_CODECS!r}) & set(sys.modules))\n"
                "print(loaded); sys.exit(1 if loaded else 0)\n")
        done = subprocess.run([sys.executable, "-I", "-S", "-c", code], capture_output=True, text=True, check=False)
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)


if __name__ == "__main__":
    unittest.main()
