# Copyright (c) 2026 Aptix Bio
#
# RTM Testing_05
"""tools/decode_goldens: the cipher goldens' step (CipherGoldens_32.17): their names, the command lines
that make them, the synthetic patient they carry, their I2S pairs and their scores' pins.

Every case runs with the standard library alone, as CI's bare interpreter runs it.
Run: python3 -m unittest discover -s tools/tests
"""

import json
import sys
import unittest
from pathlib import Path, PurePosixPath

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))

from decode_goldens import RecipeError  # noqa: E402
from decode_goldens.cipher_goldens import (I2S_PAIRS, I2S_VERSION, bundle_bytes, cipher_arguments,  # noqa: E402
                                           clinical_arguments, score_line)
from decode_goldens.layout import (CIPHER_GOLDENS, SOURCE_PIXELS, SOURCES, Encoding, encodes,  # noqa: E402
                                   golden_paths, rgb_path, source_path)

# I2S 0.1's keys (the Iris Interoperability Specification's spec/i2s_keys.json, version 0.1).
_I2S_01_KEYS = {"DigitalImageIdentifier", "DigitalImageIdentifierIsPHI", "Manufacturer", "ManufacturerModelName",
                "DeviceSerialNumber", "SoftwareVersions", "UniqueDeviceIdentifier", "AcquisitionDateTime"}
# HL7's code for test data among a resource's security labels.
_TEST_DATA = ("http://terminology.hl7.org/CodeSystem/v3-ActReason", "HTEST")


class CipherLayout(unittest.TestCase):
    def test_the_set_is_the_sources_the_single_planes_pixels_the_encodes_then_the_cipher_goldens(self) -> None:
        self.assertEqual(golden_paths(), tuple(source_path(name) for name in SOURCES) + SOURCE_PIXELS
                         + tuple(encode.golden for encode in encodes())
                         + tuple(golden.golden for golden in CIPHER_GOLDENS))

    def test_the_cipher_goldens_are_the_single_plane_as_jpeg_and_av1_trained_on_the_cpu(self) -> None:
        self.assertEqual([str(golden.golden) for golden in CIPHER_GOLDENS],
                         ["cipher/grid_8x8.jpeg.cpu.iris", "cipher/grid_8x8.av1.cpu.iris"])
        self.assertEqual([str(golden.log) for golden in CIPHER_GOLDENS],
                         ["cipher/grid_8x8.jpeg.cpu.log", "cipher/grid_8x8.av1.cpu.log"])
        self.assertEqual(SOURCE_PIXELS, (rgb_path("grid_8x8"),))


class CommandLines(unittest.TestCase):
    def test_a_cipher_golden_is_the_encoders_reference_model_with_the_i2s_pairs(self) -> None:
        golden = next(g for g in CIPHER_GOLDENS if g.encoding is Encoding.AV1)
        arguments = cipher_arguments(Path("bin") / "IrisSlideEncoder", Path("set"), golden, Path("work"))
        expected = [str(Path("bin") / "IrisSlideEncoder"), "-s", str(Path("set") / "src" / "grid_8x8" / "grid_8x8.dcm"),
                    "-o", "work", "-e", "av1", "-q", "90", "--tier", "cpu", "--model", "reference", "--precision", "fp16", "--ssim", "on"]
        for key, value in I2S_PAIRS:
            expected += ["--i2s", f"{key}={value}"]
        expected += ["--i2s-version", I2S_VERSION]
        self.assertEqual(arguments, expected)

    def test_the_patient_is_appended_as_fhir_json(self) -> None:
        self.assertEqual(clinical_arguments(Path("bin") / "IrisSlideClinical", Path("work") / "s.iris", Path("work") / "p.json"),
                         [str(Path("bin") / "IrisSlideClinical"), "-s", str(Path("work") / "s.iris"),
                          "-c", str(Path("work") / "p.json"), "-e", "fhir-json"])


class SyntheticPatient(unittest.TestCase):
    def setUp(self) -> None:
        self.bundle = json.loads(bundle_bytes())
        self.resources = {entry["resource"]["resourceType"]: entry["resource"] for entry in self.bundle["entry"]}

    def test_the_bundle_is_the_same_bytes_every_time(self) -> None:
        self.assertEqual(bundle_bytes(), bundle_bytes())

    def test_the_bundle_holds_a_patient_and_a_specimen_every_one_marked_test_data(self) -> None:
        self.assertEqual(self.bundle["resourceType"], "Bundle")
        self.assertEqual(set(self.resources), {"Patient", "Specimen"})
        for resource in (self.bundle, *self.resources.values()):
            with self.subTest(resource=resource["resourceType"]):
                tags = {(tag["system"], tag["code"]) for tag in resource["meta"]["security"]}
                self.assertIn(_TEST_DATA, tags)

    def test_the_patient_and_specimen_are_named_as_test_data(self) -> None:
        patient, specimen = self.resources["Patient"], self.resources["Specimen"]
        official = next(name for name in patient["name"] if name["use"] == "official")
        self.assertEqual((official["family"], official["given"]), ("Golden", ["Test", "Patient"]))
        mrn = next(identifier for identifier in patient["identifier"]
                   if identifier["type"]["coding"][0]["code"] == "MR")
        self.assertTrue(mrn["value"].startswith("TEST-"))
        self.assertTrue(specimen["accessionIdentifier"]["value"].startswith("TEST-"))


class CodedSpecimen(unittest.TestCase):
    """The specimen is coded in SNOMED CT as FHIR R4 binds it (each concept active and its preferred term
    read from tx.fhir.org, 2026-12-03), and every resource carries its narrative (dom-6)."""

    SNOMED = "http://snomed.info/sct"

    def setUp(self) -> None:
        self.bundle = json.loads(bundle_bytes())
        self.resources = {entry["resource"]["resourceType"]: entry["resource"] for entry in self.bundle["entry"]}

    def coded(self, concept: dict, code: str, display: str) -> None:
        self.assertEqual(concept["coding"], [{"system": self.SNOMED, "code": code, "display": display}])

    def test_the_specimen_is_a_tissue_biopsy_of_soft_tissue_stained_with_hematoxylin_and_eosin(self) -> None:
        specimen = self.resources["Specimen"]
        self.assertEqual(specimen["status"], "available")
        self.coded(specimen["type"], "119376003", "Tissue specimen")
        self.coded(specimen["collection"]["method"], "86273004", "Biopsy")
        self.coded(specimen["collection"]["bodySite"], "87784001", "Soft tissue")
        (processing,) = specimen["processing"]
        self.coded(processing["procedure"], "104210008", "Hematoxylin and eosin stain method")

    def test_the_specimen_names_its_patient_by_the_bundle_entry(self) -> None:
        patient_url = next(entry["fullUrl"] for entry in self.bundle["entry"] if entry["resource"]["resourceType"] == "Patient")
        self.assertEqual(self.resources["Specimen"]["subject"], {"reference": patient_url})

    def test_the_bundle_is_a_collection_and_every_resource_has_its_narrative(self) -> None:
        self.assertEqual(self.bundle["type"], "collection")
        for resource in self.resources.values():
            with self.subTest(resource=resource["resourceType"]):
                self.assertEqual(resource["text"]["status"], "generated")
                self.assertTrue(resource["text"]["div"].startswith('<div xmlns="http://www.w3.org/1999/xhtml">'))


class I2sPairs(unittest.TestCase):
    def test_each_pair_is_an_i2s_01_key_and_the_slide_identifier_is_test_data_not_phi(self) -> None:
        pairs = dict(I2S_PAIRS)
        self.assertEqual(I2S_VERSION, "0.1")
        self.assertLessEqual(set(pairs), _I2S_01_KEYS)
        self.assertTrue(pairs["DigitalImageIdentifier"].startswith("TEST-"))
        self.assertEqual(pairs["DigitalImageIdentifierIsPHI"], "false")


class Scores(unittest.TestCase):
    LOG = ("slide = grid_8x8.av1.iris\ntrainer = cpu\ndecoded_psnr_db = 36.8818\nnetwork_psnr_db = 38.5692\n"
           "final_psnr_db = 38.5730\nfinal_ssim = 0.971538\n")

    def test_a_score_pin_is_the_golden_and_its_logs_final_model_and_decoded_scores(self) -> None:
        self.assertEqual(score_line(PurePosixPath("cipher/grid_8x8.av1.cpu.iris"), self.LOG),
                         '    "cipher/grid_8x8.av1.cpu.iris|38.5730|0.971538|38.5692|36.8818"')

    def test_a_log_missing_a_score_fails_naming_it(self) -> None:
        with self.assertRaisesRegex(RecipeError, "final_ssim"):
            score_line(PurePosixPath("cipher/grid_8x8.av1.cpu.iris"), "final_psnr_db = 38.5730\n")


if __name__ == "__main__":
    unittest.main()
