# Copyright (c) 2026 Aptix Bio
#
# RTM Testing_05
"""The cipher goldens (CipherGoldens_32.17): the single-plane source encoded with its slide model,
as an encode of this repository's encoder writes it by default, with the scanner's I2S pairs and a
synthetic patient's clinical stream, so a reader of the set meets the model, the codebook, the
index streams, the attributes and the clinical record in one small file.

Each is the encoder's command line (the reference model trained on the CPU, the same bytes on every
platform, ARCHITECTURE D40), then IrisSlideClinical appending the patient as FHIR JSON. The patient
and the slide's identifiers are test data and say so: TEST- values, and HL7's HTEST security label on
every resource. The encoder writes its log beside each, whose final PSNR and SSIM against the source
the set pins (`scores`), SSIM asked for with `--ssim on`. The standard library alone.
"""

import json
import shutil
import subprocess
from pathlib import Path, PurePosixPath

from decode_goldens import RecipeError
from decode_goldens.layout import CIPHER_GOLDENS, GOLDEN_QUALITY, CipherGolden

# The longest one encode may take, in seconds: an encode with its model takes about 13 s.
CIPHER_TIMEOUT_S = 600

# The I2S version the pairs follow, and the pairs: I2S 0.1's keys (the Iris Interoperability
# Specification's spec/i2s_keys.json), the scanner's identity synthetic and the slide's identifier a
# TEST- value marked as not PHI. Ordered, so the command line is the same every time.
I2S_VERSION = "0.1"
I2S_PAIRS = (
    ("DigitalImageIdentifier", "TEST-S26-000001-A1-1"),
    ("DigitalImageIdentifierIsPHI", "false"),
    ("Manufacturer", "TEST MANUFACTURER"),
    ("ManufacturerModelName", "TEST SCANNER"),
    ("DeviceSerialNumber", "TEST-0000"),
    ("SoftwareVersions", "decode-goldens-recipe"),
    ("AcquisitionDateTime", "20261203120000.000000+0000"),
)

# HL7's security label for test data (http://terminology.hl7.org/CodeSystem/v3-ActReason, code HTEST,
# "test health data"), on the bundle and on each resource.
_TEST_DATA = {"security": [{"system": "http://terminology.hl7.org/CodeSystem/v3-ActReason", "code": "HTEST",
                            "display": "test health data"}]}
_MRN = {"coding": [{"system": "http://terminology.hl7.org/CodeSystem/v2-0203", "code": "MR", "display": "Medical record number"}]}
_SNOMED = "http://snomed.info/sct"


def _snomed(code: str, display: str) -> dict[str, object]:
    """A SNOMED CT concept as a FHIR CodeableConcept: its code and preferred term, and the term as text."""
    return {"coding": [{"system": _SNOMED, "code": code, "display": display}], "text": display}


def _narrative(text: str) -> dict[str, str]:
    """A resource's generated narrative (FHIR's dom-6 best practice): its summary as XHTML."""
    return {"status": "generated", "div": f'<div xmlns="http://www.w3.org/1999/xhtml">{text}</div>'}


# A synthetic patient and the specimen the slide was cut from: a FHIR R4 (4.0.1) Bundle of type
# collection, as a laboratory's record is written into a slide, every value made up and named as test
# data. The specimen is coded in SNOMED CT (the International edition, 2026-07-01, each concept active
# and its preferred term read from HL7's terminology server, tx.fhir.org, 2026-12-03): a tissue specimen
# (119376003) taken by biopsy (86273004) from soft tissue (87784001), and stained with hematoxylin and
# eosin (104210008, a procedure, as Specimen.processing.procedure takes).
_PATIENT_URL = "urn:uuid:7e1b0c5e-0000-4000-8000-000000000001"
PATIENT_BUNDLE = {
    "resourceType": "Bundle",
    "type": "collection",
    "meta": _TEST_DATA,
    "entry": [
        {"fullUrl": _PATIENT_URL,
         "resource": {"resourceType": "Patient", "id": "test-golden-patient", "meta": _TEST_DATA,
                      "text": _narrative("Test Patient Golden, synthetic test data, MRN TEST-0000001"),
                      "identifier": [{"use": "usual", "type": _MRN, "system": "urn:oid:2.16.840.1.113883.19.5", "value": "TEST-0000001"}],
                      "active": True,
                      "name": [{"use": "official", "family": "Golden", "given": ["Test", "Patient"]}],
                      "gender": "unknown", "birthDate": "1970-01-01"}},
        {"fullUrl": "urn:uuid:7e1b0c5e-0000-4000-8000-000000000002",
         "resource": {"resourceType": "Specimen", "id": "test-golden-specimen", "meta": _TEST_DATA,
                      "text": _narrative("Tissue specimen TEST-S26-000001 from soft tissue by biopsy, stained with hematoxylin and eosin; synthetic test data"),
                      "accessionIdentifier": {"system": "urn:oid:2.16.840.1.113883.19.5", "value": "TEST-S26-000001"},
                      "status": "available",
                      "type": _snomed("119376003", "Tissue specimen"),
                      "subject": {"reference": _PATIENT_URL},
                      "receivedTime": "2026-12-02T11:00:00Z",
                      "collection": {"collectedDateTime": "2026-12-02T09:00:00Z",
                                     "method": _snomed("86273004", "Biopsy"),
                                     "bodySite": _snomed("87784001", "Soft tissue")},
                      "processing": [{"description": "Hematoxylin and eosin staining",
                                      "procedure": _snomed("104210008", "Hematoxylin and eosin stain method"),
                                      "timeDateTime": "2026-12-02T15:00:00Z"}]}},
    ],
}


def bundle_bytes() -> bytes:
    """The patient bundle as the clinical stream holds it: compact JSON, its keys sorted, ASCII, so the
    stream is the same bytes every time."""
    return json.dumps(PATIENT_BUNDLE, sort_keys=True, separators=(",", ":"), ensure_ascii=True).encode("ascii")


def cipher_arguments(executable: Path, folder: Path, golden: CipherGolden, work: Path) -> list[str]:
    """The encoder's command line that writes `golden` into `work` from the set's source in `folder`: on the
    CPU, the reference model in fp16, named so that the goldens do not move with the encoder's default precision, and the log's SSIM, which the pins hold and the encoder scores only when asked
    (ScoreOnce_45.5)."""
    arguments = [str(executable), "-s", str(folder / golden.source), "-o", str(work), "-e", str(golden.encoding),
                 "-q", str(GOLDEN_QUALITY), "--tier", "cpu", "--model", "reference", "--precision", "fp16", "--ssim", "on"]
    for key, value in I2S_PAIRS:
        arguments += ["--i2s", f"{key}={value}"]
    return arguments + ["--i2s-version", I2S_VERSION]


def clinical_arguments(executable: Path, slide: Path, bundle: Path) -> list[str]:
    """IrisSlideClinical's command line that appends the patient bundle to `slide` in place."""
    return [str(executable), "-s", str(slide), "-c", str(bundle), "-e", "fhir-json"]


def _run(arguments: list[str], what: PurePosixPath) -> None:
    try:
        done = subprocess.run(arguments, capture_output=True, text=True, check=False, timeout=CIPHER_TIMEOUT_S)
    except subprocess.TimeoutExpired as error:
        raise RecipeError(f"{what}: ran past {CIPHER_TIMEOUT_S} s: {arguments}") from error
    if done.returncode != 0:
        raise RecipeError(f"{what}: exited {done.returncode}: {arguments}\n{done.stdout}{done.stderr}")


def encode_cipher_goldens(encoder: Path, clinical: Path, folder: Path) -> list[str]:
    """Writes the cipher goldens and their logs under `folder`'s cipher/, each encoded into a work folder,
    its patient appended, then moved into place; one line per golden."""
    for tool in (encoder, clinical):
        if not tool.is_file():
            raise RecipeError(f"{tool}: not there; build the IrisSlideEncoder and IrisSlideClinical targets first")
    written = []
    for golden in CIPHER_GOLDENS:
        work = folder / golden.golden.parent / f".work_{golden.encoding}"
        shutil.rmtree(work, ignore_errors=True)
        work.mkdir(parents=True)
        _run(cipher_arguments(encoder, folder, golden, work), golden.golden)
        made = work / f"{golden.source.stem}.{golden.encoding}.iris"
        if not made.is_file():
            raise RecipeError(f"{golden.golden}: the encoder exited 0 and wrote no {made}")
        bundle = work / "patient.json"
        bundle.write_bytes(bundle_bytes())
        _run(clinical_arguments(clinical, made, bundle), golden.golden)
        made.replace(folder / golden.golden)
        made.with_suffix(".log").replace(folder / golden.log)
        shutil.rmtree(work)
        target = folder / golden.golden
        written.append(f"{target}: {target.stat().st_size} bytes")
    return written


_SCORES = ("final_psnr_db", "final_ssim", "network_psnr_db", "decoded_psnr_db")
# The indent of an entry inside tests/decode_goldens_pins.cmake's set(DECODE_GOLDEN_CIPHER_SCORES ...).
_INDENT = "    "


def score_line(golden: PurePosixPath, log: str) -> str:
    """The golden's entry of DECODE_GOLDEN_CIPHER_SCORES, read from its log's `key = value` lines:
    <golden>|<final PSNR>|<final SSIM>|<model PSNR>|<decoded PSNR>. Fails naming a score the log lacks."""
    values = dict(line.split(" = ", 1) for line in log.splitlines() if " = " in line)
    missing = [key for key in _SCORES if key not in values]
    if missing:
        raise RecipeError(f"{golden}: its log has no {', '.join(missing)}")
    return f'{_INDENT}"{golden}|' + "|".join(values[key] for key in _SCORES) + '"'


def score_lines(folder: Path) -> list[str]:
    """Every cipher golden's score entry, read from its log under `folder`."""
    lines = []
    for golden in CIPHER_GOLDENS:
        log = folder / golden.log
        if not log.is_file():
            raise RecipeError(f"{log}: not found; the cipher step writes it")
        lines.append(score_line(golden.golden, log.read_text(encoding="utf-8")))
    return lines
