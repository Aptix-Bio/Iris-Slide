# Copyright (c) 2026 Aptix Bio
#
# RTM Api_10, Bindings_01
"""Slide.get_clinical_stream (ClinicalStreamRead_6.10) and Metadata.icc_profile as bytes
(IccProfileBytes_15.6), against the installed module.

The slides are the hosted decode goldens, which the Python build's python_goldens_fetch test fetches
and names in IRIS_SLIDE_GOLDENS. The two cipher goldens carry the recipe's synthetic patient as their
clinical stream.

The stub slide is a copy of grid_8x8.jpeg.iris (64 tiles). Its clinical stream is appended in the
test by the IrisSlideClinical command, which the Python build names in IRIS_SLIDE_CLINICAL, since the
Python module writes no clinical stream of its own. The test patient is made up.

No golden carries an ICC profile, so the profile's type is checked on an empty one.
"""
from __future__ import annotations

import json
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

from Iris import Slide

# The command's --encoding names (src/ClinicalMain.cpp) and the ClinicalEncoding each is stored as.
ENCODINGS = {
    "fhir-json": "CLINICAL_FHIR_JSON",
    "hl7-v2": "CLINICAL_HL7_V2",
    "fastfhir": "CLINICAL_FASTFHIR",
}
# The hosted cipher goldens (tests/decode_goldens.cmake), each carrying the recipe's test patient.
GOLDEN_CIPHERS = ("grid_8x8.jpeg.cpu.iris", "grid_8x8.av1.cpu.iris")
# A stream holding a byte that is not UTF-8 (0xA8), so a binding that decodes it as text fails.
TEST_PATIENT = b'{"resourceType":"Patient","name":[{"family":"PATIENT","given":["Test"]}],"note":"\xa8"}'


def environment(name: str) -> Path:
    value = os.environ.get(name)
    if not value:
        raise RuntimeError(f"{name} is unset; the Python build's python_encoder test sets it")
    return Path(value)


def golden_copy(folder: str) -> Path:
    copy = Path(folder) / "grid_8x8.jpeg.iris"
    shutil.copyfile(environment("IRIS_SLIDE_GOLDENS") / "iris" / "grid_8x8.jpeg.iris", copy)
    return copy


def append_clinical(slide: Path, folder: str, encoding: str, stream: bytes) -> None:
    clinical = Path(folder) / "clinical.bin"
    clinical.write_bytes(stream)
    subprocess.run([str(environment("IRIS_SLIDE_CLINICAL")), "--slide", str(slide), "--clinical", str(clinical),
                    "--encoding", encoding], check=True, capture_output=True)


def clinical_stream(slide: Path) -> tuple[Slide.ClinicalEncoding, bytes]:
    """The slide's clinical stream, read in a call of its own so the slide's mapping is released before
    the folder is removed: Windows refuses to delete a file a process has mapped."""
    info = Slide.open_slide(str(slide)).get_clinical_stream()
    return info.encoding, info.stream


class ClinicalStreamTest(unittest.TestCase):
    def test_each_encoding_reads_back_as_written(self) -> None:
        for name, encoding in ENCODINGS.items():
            with self.subTest(encoding=name), tempfile.TemporaryDirectory() as folder:
                slide = golden_copy(folder)
                append_clinical(slide, folder, name, TEST_PATIENT)
                self.assertTrue(Slide.validate_slide_path(str(slide)).succeeded())
                self.assertEqual(clinical_stream(slide), (getattr(Slide.ClinicalEncoding, encoding), TEST_PATIENT))

    def test_the_cipher_goldens_carry_the_recipes_test_patient(self) -> None:
        # The hosted cipher goldens, as tools/decode_goldens/cipher_goldens.py made them: a synthetic
        # patient and specimen, a FHIR R4 Bundle appended as FHIR JSON.
        for golden in GOLDEN_CIPHERS:
            with self.subTest(golden=golden):
                encoding, stream = clinical_stream(environment("IRIS_SLIDE_GOLDENS") / "cipher" / golden)
                self.assertEqual(encoding, Slide.ClinicalEncoding.CLINICAL_FHIR_JSON)
                bundle = json.loads(stream)
                self.assertEqual(bundle["resourceType"], "Bundle")
                resources = [entry["resource"] for entry in bundle["entry"]]
                self.assertEqual([resource["resourceType"] for resource in resources], ["Patient", "Specimen"])
                self.assertIn("TEST-0000001", [identifier["value"] for identifier in resources[0]["identifier"]])

    def test_a_slide_with_no_stream_has_none(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            self.assertEqual(clinical_stream(golden_copy(folder)),
                             (Slide.ClinicalEncoding.CLINICAL_UNDEFINED, b""))


class IccProfileTest(unittest.TestCase):
    def test_the_icc_profile_is_bytes(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            result, info = Slide.open_slide(str(golden_copy(folder))).get_info()
            self.assertTrue(result.succeeded())
            self.assertIsInstance(info.metadata.icc_profile, bytes)


if __name__ == "__main__":
    unittest.main()
