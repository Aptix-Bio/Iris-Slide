# Copyright (c) 2026 Aptix Bio
#
# RTM Bindings_01
"""Iris.Encoder's binding (Bindings_01; EncoderBindings_25.1, decided 2026-11-27).

The binding converts Python's arguments to the encoder's EncoderDesc, takes its defaults from the
core, and raises every refusal: ValueError for an argument it cannot convert, RuntimeError for a
Result the encoder returns failed. The encode itself is tested in C++ (tests/dicom_source_test.cpp);
these run against the installed module: cmake --install, then ctest in the Python build.
"""
import contextlib
import io
import os
import tempfile
import unittest
from pathlib import Path

from Iris import Slide
from Iris.Encoder import (EncoderState, create_encoder, encode_slide_file, encoder_output_name)

FINEST_LAYER = 3   # an 8 x 8-tile golden at layer step 2 has four layers
FINEST_TILES = 64
GOLDEN_QUALITY = 90      # the goldens' named quality (tests/encode_goldens_case.cmake)
GOLDEN_LAYER_STEP = 2


def goldens() -> Path:
    folder = os.environ.get("IRIS_SLIDE_GOLDENS")
    if not folder:
        raise RuntimeError("IRIS_SLIDE_GOLDENS is unset; the Python build's python_goldens_fetch test sets it")
    return Path(folder)


class EncoderBindingTest(unittest.TestCase):
    def test_output_name_is_the_source_stem_and_encoding(self) -> None:
        # RTM Encode_30: AV1 is the encoder's own encoding (CommandDefaults_45.34).
        self.assertEqual(encoder_output_name("slides/synthetic.dcm"), "synthetic.av1.iris")
        self.assertEqual(encoder_output_name("slides/synthetic.dcm", "jpeg"), "synthetic.jpeg.iris")

    # RTM Encode_13
    def test_unknown_encoding_is_a_value_error_naming_it(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            with self.assertRaisesRegex(ValueError, '"webp"'):
                create_encoder(str(Path(folder) / "absent.dcm"), folder, encoding="webp")

    # RTM Encode_16
    def test_effort_above_six_and_jpeg_effort_are_refused_by_the_core(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            with self.assertRaisesRegex(RuntimeError, "effort 7"):
                create_encoder(str(Path(folder) / "absent.dcm"), folder, encoding="av1", effort=7)
            with self.assertRaisesRegex(RuntimeError, "effort 2 is refused for TILE_ENCODING_JPEG"):
                create_encoder(str(Path(folder) / "absent.dcm"), folder, encoding="jpeg", effort=2)

    # RTM Encode_35
    def test_tier_is_a_named_one_and_one_that_does_not_apply_is_refused_by_the_core(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            with self.assertRaisesRegex(ValueError, '"gpu"'):
                create_encoder(str(Path(folder) / "absent.dcm"), folder, tier="gpu")
            # A device's tier makes AV1 tiles alone, so each is refused for JPEG tiles by name, in a build that carries it
            # or, for the build's reason, in one that does not.
            for name in ("parent", "vulkan"):
                with self.assertRaisesRegex(RuntimeError, f"the {name} tier is refused"):
                    create_encoder(str(Path(folder) / "absent.dcm"), folder, encoding="jpeg", tier=name)
            with self.assertRaisesRegex(RuntimeError, "absent.dcm"):   # the CPU's applies to every encode
                create_encoder(str(Path(folder) / "absent.dcm"), folder, encoding="jpeg", tier="cpu")

    # RTM Encode_12
    def test_write_order_is_row_or_completion(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            with self.assertRaisesRegex(ValueError, '"sideways"'):
                create_encoder(str(Path(folder) / "absent.dcm"), folder, write_order="sideways")
            with self.assertRaisesRegex(RuntimeError, "absent.dcm"):
                create_encoder(str(Path(folder) / "absent.dcm"), folder, write_order="completion")

    # RTM Encode_13
    def test_av1_without_a_named_subsampling_takes_420(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            # The source is absent, so the refusal names it: every option, 4:2:0 included, passed.
            with self.assertRaisesRegex(RuntimeError, "absent.dcm"):
                create_encoder(str(Path(folder) / "absent.dcm"), folder, encoding="av1")

    # RTM Encode_13
    def test_av1_with_chroma_other_than_420_is_refused_by_the_core(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            with self.assertRaisesRegex(RuntimeError, "4:2:0"):
                create_encoder(str(Path(folder) / "absent.dcm"), folder, encoding="av1", subsampling="444")

    def test_states_are_the_public_five(self) -> None:
        self.assertEqual([state.name for state in EncoderState.__members__.values()],
                         ["READY", "ACTIVE", "DONE", "FAILED", "INTERRUPTED"])

    def test_unknown_subsampling_is_a_value_error_naming_it(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            with self.assertRaisesRegex(ValueError, '"411"'):
                create_encoder(str(Path(folder) / "absent.dcm"), folder, subsampling="411")

    def test_a_number_too_large_to_hold_is_refused_instead_of_wrapped(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            with self.assertRaisesRegex(ValueError, "quality 65626"):
                create_encoder(str(Path(folder) / "absent.dcm"), folder, quality=65626)

    def test_a_failed_result_is_a_runtime_error_naming_the_source(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            source = Path(folder) / "absent.dcm"
            with self.assertRaisesRegex(RuntimeError, "absent.dcm"):
                create_encoder(str(source), folder)
            with self.assertRaisesRegex(RuntimeError, "absent.dcm"):
                encode_slide_file(str(source), folder, show_progress=False)

    # RTM Encode_24
    def test_validate_reaches_the_core(self) -> None:
        # The source is absent, so a validate the core took is refused naming it; a validate the core
        # refused (a build without ONNX Runtime) names the build option instead.
        with tempfile.TemporaryDirectory() as folder:
            with self.assertRaisesRegex(RuntimeError, "absent.dcm|IRIS_SLIDE_ONNX_RUNTIME"):
                create_encoder(str(Path(folder) / "absent.dcm"), folder, validate=True)
            with self.assertRaisesRegex(RuntimeError, "absent.dcm|IRIS_SLIDE_ONNX_RUNTIME"):
                encode_slide_file(str(Path(folder) / "absent.dcm"), folder, show_progress=False, validate=True)

    # RTM Encode_22
    def test_model_is_reference_or_none_and_anything_else_is_a_value_error_naming_it(self) -> None:
        # The source is absent, so a model the binding took reaches the core, which refuses the source.
        with tempfile.TemporaryDirectory() as folder:
            with self.assertRaisesRegex(ValueError, '"network"'):
                create_encoder(str(Path(folder) / "absent.dcm"), folder, model="network")
            with self.assertRaisesRegex(RuntimeError, "absent.dcm"):
                create_encoder(str(Path(folder) / "absent.dcm"), folder, model="none")

    # RTM Encode_20
    def test_precision_is_fp16_or_uint8_and_the_reference_models_alone(self) -> None:
        # The source is absent, so a precision the binding and the core took is refused naming the
        # source; one the binding refuses is a ValueError naming it; a precision with no model the core
        # refuses before it reads the source.
        with tempfile.TemporaryDirectory() as folder:
            source = str(Path(folder) / "absent.dcm")
            with self.assertRaisesRegex(ValueError, '"int4"'):
                create_encoder(source, folder, precision="int4")
            with self.assertRaisesRegex(RuntimeError, "absent.dcm"):
                create_encoder(source, folder, precision="uint8")
            with self.assertRaisesRegex(RuntimeError, "precision uint8 was asked for with a model other than MODEL_REFERENCE"):
                create_encoder(source, folder, model="none", precision="uint8")
            with self.assertRaisesRegex(RuntimeError, "absent.dcm"):
                encode_slide_file(source, folder, show_progress=False, precision="uint8")

    # RTM Encode_12, Encode_35
    def test_an_encode_runs_to_its_file_whose_tiles_read_as_the_goldens(self) -> None:
        # encode_slide_file dispatches the encode, polls it to its end and returns the file it wrote. The hosted golden
        # source grid_8x8.dcm, JPEG at quality 90 with no model on the CPU tier as its golden was made (tests/encode_goldens_case.cmake), its tiles written as each
        # completes: every finest tile reads as the golden's.
        with tempfile.TemporaryDirectory() as folder:
            shown = io.StringIO()
            with contextlib.redirect_stdout(shown):
                written = encode_slide_file(str(goldens() / "src" / "grid_8x8" / "grid_8x8.dcm"), folder, encoding="jpeg",
                                            quality=GOLDEN_QUALITY, layer_step=GOLDEN_LAYER_STEP, model="none", tier="cpu",
                                            write_order="completion", show_progress=True)
            self.assertEqual(Path(written), Path(folder) / "grid_8x8.jpeg.iris")
            self.assertTrue(shown.getvalue().endswith("\n"))   # the progress line ended
            # Read in a call of its own, so every object holding the slide's mapping is released before the folder is
            # removed: Windows refuses to delete a file a process has mapped.
            self.reads_as_golden(written)

    def reads_as_golden(self, written: str) -> None:
        """Every finest tile of the slide written reads as the hosted golden grid_8x8.jpeg.iris's, as decoded."""
        encoded, golden = Slide.open_slide(written), Slide.open_slide(str(goldens() / "iris" / "grid_8x8.jpeg.iris"))
        for tile in range(FINEST_TILES):
            pixels, _ = encoded.read_tile(FINEST_LAYER, tile, correction=Slide.TileCorrection.DECODED)
            expected, _ = golden.read_tile(FINEST_LAYER, tile, correction=Slide.TileCorrection.DECODED)
            self.assertEqual(pixels.tobytes(), expected.tobytes(), f"tile {tile}")

    def test_concurrency_zero_is_refused_by_the_core(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            with self.assertRaisesRegex(RuntimeError, "concurrency 0"):
                create_encoder(str(Path(folder) / "absent.dcm"), folder, concurrency=0)


if __name__ == "__main__":
    unittest.main()
