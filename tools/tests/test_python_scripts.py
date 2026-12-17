# Copyright (c) 2026 Aptix Bio
#
"""The ci-python cell's CMake scripts: scripts/python_venv.cmake and scripts/check_python_stubs.cmake.

StubsCurrent_15.7 (RTM Bindings_02; PIPELINE.md rule 13). Each case runs the script with `cmake -P` as
the job does. The stub check runs against a stand-in interpreter that answers the version query and
writes fixed stubs, so its comparison is tested without a built module or pybind11-stubgen.
Run: python3 -m unittest discover -s tools/tests
"""

import os
import shutil
import stat
import subprocess
import sys
import tempfile
import textwrap
import unittest
from pathlib import Path

_ROOT = Path(__file__).resolve().parent.parent.parent
_VENV = _ROOT / "scripts" / "python_venv.cmake"
_STUBS = _ROOT / "scripts" / "check_python_stubs.cmake"
# The stubs the python_stubs target writes, by the module each comes from (CMakeLists.txt).
_GENERATED = ("Iris/Encoder/encoder.pyi", "Iris/iris_core/__init__.pyi", "Iris/Slide.pyi")
_STUB_TEXT = "def get_clinical_stream() -> bytes: ...\n"

# A stand-in for the venv's interpreter: the version query prints the pin, and `-m pybind11_stubgen
# MODULE -o OUT` writes STUB_TEXT where pybind11-stubgen writes MODULE's stub.
_FAKE_PYTHON = textwrap.dedent(f"""\
    #!{sys.executable}
    import os, sys
    from pathlib import Path
    if sys.argv[1:3] == ["-I", "-c"]:
        print("3.0.0")
        sys.exit(0)
    module, out = sys.argv[3], Path(sys.argv[5])
    stub = {{"Iris.Encoder.encoder": "Iris/Encoder/encoder.pyi", "Iris.iris_core": "Iris/iris_core/__init__.pyi",
            "Iris.Slide": "Iris/Slide.pyi"}}[module]
    (out / stub).parent.mkdir(parents=True, exist_ok=True)
    (out / stub).write_text(os.environ["STUB_TEXT"])
    """)


def _run(script: Path, defines: dict[str, str], environment: dict[str, str] | None = None) -> subprocess.CompletedProcess[str]:
    arguments = [shutil.which("cmake") or "cmake", *[f"-D{key}={value}" for key, value in defines.items()], "-P", str(script)]
    return subprocess.run(arguments, env={**os.environ, **(environment or {})}, capture_output=True, text=True, check=False)


def _said(done: subprocess.CompletedProcess[str]) -> str:
    return " ".join((done.stdout + done.stderr).split())


class PythonVenv(unittest.TestCase):
    def test_each_missing_definition_fails_naming_it(self) -> None:
        for missing in ("DEST", "REQUIREMENTS"):
            with self.subTest(missing=missing):
                defines = {"DEST": "venv", "REQUIREMENTS": "requirements.txt"}
                del defines[missing]
                done = _run(_VENV, defines)
                self.assertNotEqual(done.returncode, 0)
                self.assertIn(f"python_venv.cmake needs -D{missing}=", _said(done))

    def test_an_absent_requirements_file_fails_naming_it_before_a_venv_is_made(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            dest, requirements = Path(folder) / "venv", Path(folder) / "absent.txt"
            done = _run(_VENV, {"DEST": str(dest), "REQUIREMENTS": str(requirements)})
            self.assertNotEqual(done.returncode, 0)
            self.assertIn(f"the requirements file {requirements} does not exist", _said(done))
            self.assertFalse(dest.exists())


class CheckPythonStubs(unittest.TestCase):
    def setUp(self) -> None:
        self._folder = tempfile.TemporaryDirectory()
        self.folder = Path(self._folder.name)
        self.python = self.folder / "python"
        self.python.write_text(_FAKE_PYTHON)
        self.python.chmod(self.python.stat().st_mode | stat.S_IXUSR)
        self.requirements = self.folder / "requirements.txt"
        self.requirements.write_text("numpy==2.5.5 \\\n    --hash=sha256:00\npybind11-stubgen==3.0.0 \\\n    --hash=sha256:00\n")
        self.source = self.folder / "committed"
        for stub in _GENERATED:
            (self.source / stub).parent.mkdir(parents=True, exist_ok=True)
            (self.source / stub).write_text(_STUB_TEXT)

    def tearDown(self) -> None:
        self._folder.cleanup()

    def _check(self) -> subprocess.CompletedProcess[str]:
        return _run(_STUBS, {"PYTHON": str(self.python), "SOURCE": str(self.source), "OUT": str(self.folder / "out"),
                             "REQUIREMENTS": str(self.requirements)}, {"STUB_TEXT": _STUB_TEXT})

    def test_committed_stubs_equal_to_the_generators_pass(self) -> None:
        done = self._check()
        self.assertEqual(done.returncode, 0, _said(done))
        self.assertIn("3 stubs match the installed modules", _said(done))

    def test_a_stub_that_differs_fails_naming_it(self) -> None:
        (self.source / "Iris/Slide.pyi").write_text("def get_clinical_stream() -> str: ...\n")
        done = self._check()
        self.assertNotEqual(done.returncode, 0)
        self.assertIn("python/Iris/Slide.pyi", _said(done))
        self.assertNotIn("python/Iris/iris_core/__init__.pyi", _said(done))

    def test_a_stub_not_committed_fails_naming_it(self) -> None:
        (self.source / "Iris/Encoder/encoder.pyi").unlink()
        done = self._check()
        self.assertNotEqual(done.returncode, 0)
        self.assertIn("python/Iris/Encoder/encoder.pyi (not committed)", _said(done))

    def test_another_generator_version_fails_naming_both(self) -> None:
        self.requirements.write_text("pybind11-stubgen==9.9.9 \\\n    --hash=sha256:00\n")
        done = self._check()
        self.assertNotEqual(done.returncode, 0)
        self.assertIn("is '3.0.0';", _said(done))
        self.assertIn("pins 9.9.9", _said(done))

    def test_each_missing_definition_fails_naming_it(self) -> None:
        for missing in ("PYTHON", "SOURCE", "OUT", "REQUIREMENTS"):
            with self.subTest(missing=missing):
                defines = {"PYTHON": "python", "SOURCE": "python", "OUT": "out", "REQUIREMENTS": "requirements.txt"}
                del defines[missing]
                done = _run(_STUBS, defines)
                self.assertNotEqual(done.returncode, 0)
                self.assertIn(f"check_python_stubs.cmake needs -D{missing}=", _said(done))


if __name__ == "__main__":
    unittest.main()
