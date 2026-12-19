# Copyright (c) 2026 Aptix Bio
#
# RTM Api_09, Bindings_01
"""Iris.Slide.append_cipher (CipherAppendPublic_32.14, decided 2026-12-02), and the cipher read back through
Slide.get_cipher and Slide.read_tile_indices, against the installed module.

A cipher is appended to a copy of the hosted decode golden grid_8x8.jpeg.iris, which the Python build's
python_goldens_fetch test fetches and names in IRIS_SLIDE_GOLDENS, as the C++ public-header test does
(tests/cipher_append_public_test.cpp). The arguments are CipherAppendDesc's fields; a refusal is a
RuntimeError naming the field, the slide left as it was.
"""
import os
import shutil
import tempfile
import unittest
from pathlib import Path

import numpy

from Iris import Slide

TOP_LAYER = 3          # an 8 x 8-tile golden at layer step 2 has four layers
TILES = 64
CELLS = (256 // 4) ** 2
ENTRIES = 2
VALUES = 48
INDEXED = 5
MODEL = b"an opaque model ONNX Runtime refuses"   # the slide carries a model's bytes as given; these are no ONNX


def golden_copy(folder: str) -> Path:
    goldens = os.environ.get("IRIS_SLIDE_GOLDENS")
    if not goldens:
        raise RuntimeError("IRIS_SLIDE_GOLDENS is unset; the Python build's python_goldens_fetch test sets it")
    copy = Path(folder) / "grid_8x8.jpeg.iris"
    shutil.copyfile(Path(goldens) / "iris" / "grid_8x8.jpeg.iris", copy)
    return copy


class CipherAppendTest(unittest.TestCase):
    def test_a_model_codebook_and_indices_are_appended_in_place(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            slide = golden_copy(folder)
            before = slide.stat().st_size
            codebook = bytes(VALUES) + bytes([0xFD]) * VALUES          # entry 0 zero, entry 1 int8 -3
            indices = [numpy.zeros(0, numpy.uint16)] * TILES
            indices[INDEXED] = (numpy.arange(CELLS) % ENTRIES).astype(numpy.uint16)
            info = Slide.append_cipher(str(slide), layer_start=TOP_LAYER, layer_count=1, model=MODEL,
                                       model_contract=Slide.ModelContract.MODEL_CONTRACT_RGB_CORRECTIONS,
                                       codebook_role=Slide.CodebookRole.CODEBOOK_ROLE_ADDED_AFTER_MODEL,
                                       codebook_entries=ENTRIES, codebook_values=VALUES,
                                       codebook_dtype=Slide.CodebookDtype.CODEBOOK_INT8, codebook_multiplier=1.0,
                                       codebook=codebook, tile_indices=indices)
            self.assertEqual(info.at, before)
            self.assertEqual(info.stored_tiles, 1)
            self.assertEqual(slide.stat().st_size, info.at + info.total)
            # Read back in a call of its own, so every object holding the slide's mapping is released
            # before the folder is removed: Windows refuses to delete a file a process has mapped.
            self.read_back(slide, codebook, indices)

    def read_back(self, slide: Path, codebook: bytes, indices: list[numpy.ndarray]) -> None:
        """The appended slide opened, its tiles read and its cipher read back as written."""
        # The slide still opens and reads its tiles.
        opened = Slide.open_slide(str(slide))
        pixels, read = opened.read_tile(TOP_LAYER, INDEXED)
        self.assertEqual(read.length, 256)
        # And reads its cipher back as written: the entry, its model and codebook as bytes, and each
        # tile's indices, a tile with none read as entry 0.
        cipher = opened.get_cipher(TOP_LAYER)
        self.assertEqual((cipher.layer_start, cipher.layer_count), (TOP_LAYER, 1))
        self.assertEqual(cipher.model, MODEL)
        self.assertEqual(cipher.model_contract, Slide.ModelContract.MODEL_CONTRACT_RGB_CORRECTIONS)
        self.assertEqual((cipher.codebook_entries, cipher.codebook_values), (ENTRIES, VALUES))
        self.assertEqual(cipher.codebook_dtype, Slide.CodebookDtype.CODEBOOK_INT8)
        self.assertEqual(cipher.codebook, codebook)
        self.assertEqual(cipher.tile_streams, Slide.CipherStream.CIPHER_STREAM_VQ_INDICES)
        written, stored = opened.read_tile_indices(TOP_LAYER, INDEXED)
        self.assertTrue(stored.stored)
        self.assertEqual(written.shape, (256 // 4, 256 // 4))
        numpy.testing.assert_array_equal(written.reshape(-1), indices[INDEXED])
        empty, none = opened.read_tile_indices(TOP_LAYER, 0)
        self.assertFalse(none.stored)
        self.assertFalse(empty.any())
        self.assertEqual(opened.get_cipher(0).layer_count, 0)

    def test_a_model_alone_is_appended(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            slide = golden_copy(folder)
            info = Slide.append_cipher(str(slide), TOP_LAYER, 1, MODEL, Slide.ModelContract.MODEL_CONTRACT_RGB_CORRECTIONS)
            self.assertEqual(info.run_size, info.total)
            self.assertEqual(info.precision, 0)

    def test_a_refusal_names_the_field_and_leaves_the_slide_as_it_was(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            slide = golden_copy(folder)
            before = slide.read_bytes()
            with self.assertRaisesRegex(RuntimeError, "no model"):
                Slide.append_cipher(str(slide), TOP_LAYER, 1, b"", Slide.ModelContract.MODEL_CONTRACT_RGB_CORRECTIONS)
            with self.assertRaisesRegex(RuntimeError, "layers 4 to 4"):
                Slide.append_cipher(str(slide), TOP_LAYER + 1, 1, MODEL, Slide.ModelContract.MODEL_CONTRACT_RGB_CORRECTIONS)
            self.assertEqual(slide.read_bytes(), before)
            with self.assertRaises(RuntimeError):
                Slide.append_cipher(str(Path(folder) / "absent.iris"), 0, 1, MODEL,
                                    Slide.ModelContract.MODEL_CONTRACT_RGB_CORRECTIONS)


if __name__ == "__main__":
    unittest.main()
