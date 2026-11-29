# RTM Testing_05
"""tools/decode_goldens: the set's layout, the encode step's command lines and the pins step.

DecodeGoldens_30 (GoldenRecipe_30.8; RTM Testing_05). The recipe's table of the set is held against the two files that
already list it, tests/decode_goldens.cmake (the download pins) and tests/encode_goldens_case.cmake
(the encodes the tests repeat), so the three cannot drift apart. The pins step is run over a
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
from decode_goldens.layout import ENCODES, Encoding, golden_paths, source_path  # noqa: E402
from decode_goldens.pins import Pin, pin_line, pins  # noqa: E402

_DOWNLOAD_PINS = _ROOT / "tests" / "decode_goldens.cmake"
_ENCODE_CASE = _ROOT / "tests" / "encode_goldens_case.cmake"
# A quoted entry of a CMake list.
_ENTRY = re.compile(r'"([^"]+)"')
_MODULES = ("decode_goldens", "decode_goldens.layout", "decode_goldens.htj2k", "decode_goldens.dicom_frames",
            "decode_goldens.convert", "decode_goldens.pick_window", "decode_goldens.make_sources",
            "decode_goldens.encode_goldens", "decode_goldens.pins", "decode_goldens.recipe")
_CODECS = ("pydicom", "imagecodecs", "numpy", "PIL")


def _cmake_list(path: Path, name: str) -> list[list[str]]:
    """The entries of `set(<name> ...)` in a CMake file, each split at `|`. No entry holds a
    parenthesis, so the list ends at the first one."""
    text = path.read_text(encoding="utf-8")
    opening = f"set({name}\n"
    body = text[text.index(opening) + len(opening):]
    body = body[:body.index(")")]
    return [entry.split("|") for entry in _ENTRY.findall(body)]


class Layout(unittest.TestCase):
    def test_the_set_is_the_files_the_download_pins_name_in_their_order(self) -> None:
        pinned = [PurePosixPath(fields[0]) for fields in _cmake_list(_DOWNLOAD_PINS, "DECODE_GOLDENS")]
        self.assertEqual(golden_paths(), pinned)

    def test_the_encodes_are_the_ones_the_tests_repeat(self) -> None:
        repeated = _cmake_list(_ENCODE_CASE, "encodes")
        ours = [[str(encode.golden), str(source_path(encode.source)), str(encode.encoding), str(encode.layer_step)]
                for encode in ENCODES]
        self.assertEqual(ours, repeated)

    def test_each_golden_is_named_as_the_encoder_names_its_output(self) -> None:
        # The encoder writes <source stem>.<encoding>.iris into the folder it is given.
        for encode in ENCODES:
            with self.subTest(golden=str(encode.golden)):
                self.assertEqual(encode.golden.name, f"{encode.source}.{encode.encoding}.iris")
                self.assertEqual(encode.golden.parent, encode.folder)


class EncoderArguments(unittest.TestCase):
    def test_each_encode_is_one_argument_list(self) -> None:
        folder = Path("set")
        step4 = next(encode for encode in ENCODES if encode.layer_step == 4 and encode.encoding is Encoding.AV1)
        self.assertEqual(encoder_arguments(Path("bin") / "IrisSlideEncoder", folder, step4), [
            str(Path("bin") / "IrisSlideEncoder"),
            "-s", str(folder / "src" / step4.source / f"{step4.source}.dcm"),
            "-o", str(folder / "iris" / "step4"),
            "-e", "av1",
            "--layer-step", "4",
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
        self.assertEqual([pin.path for pin in found], golden_paths())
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
