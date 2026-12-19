# Copyright (c) 2026 Aptix Bio
#
# RTM Api_04, Api_07, Api_08, Bindings_01
"""Iris.Slide's tile reads (TileRead_12.6, decided 2026-11-28) and get_tile (GetTileBindings_34.2,
decided 2026-11-29), against the installed module.

The slides are the hosted decode goldens, which the Python build's python_goldens_fetch test fetches
and names in IRIS_SLIDE_GOLDENS; a run without them fails naming the variable. Each full-resolution
layer's pixels are hashed against the pin the C++ tests hold (tests/decode_goldens_pins.cmake).
"""
import hashlib
import os
import threading
import unittest
from pathlib import Path

from Iris import Slide

TOP_LAYER = 3          # an 8 x 8-tile golden at layer step 2 has four layers
TILES = 64
LENGTH = 256
RGBA = 4
STACK = 5
# The full-resolution layer's RGB as read_slide_tile returns it, from DECODE_GOLDEN_PIXELS.
PINNED = {
    "iris/grid_8x8.jpeg.iris": "ec574d37c2418124b2b078c8c41e0c0c3f626519a0395a9b55e9605518b8b789",
    "iris/grid_8x8.av1.iris": "127bf663bb8325959c9c88033bc128ae2ef71b6f192c3607261a7a6b6861954c",
    "iris/grid_8x8_z5.av1.iris": "0eae92201b88bb2479a9f0619f30006d3a692b1e2c46a263e01950dccb5853b6",
}


def goldens() -> Path:
    folder = os.environ.get("IRIS_SLIDE_GOLDENS")
    if not folder:
        raise RuntimeError("IRIS_SLIDE_GOLDENS is unset; the Python build's python_goldens_fetch test sets it")
    return Path(folder)


class TileReadTest(unittest.TestCase):
    def open(self, name: str) -> Slide.Slide:
        return Slide.open_slide(str(goldens() / name))

    def test_each_golden_reads_to_its_pinned_pixels(self) -> None:
        for name, pin in PINNED.items():
            with self.subTest(slide=name):
                slide = self.open(name)
                digest = hashlib.sha256()
                for tile in range(TILES):
                    pixels, info = slide.read_tile(TOP_LAYER, tile)
                    self.assertEqual(pixels.shape, (LENGTH, LENGTH, RGBA))
                    self.assertEqual(info.length, LENGTH)
                    self.assertEqual(info.bytes, LENGTH * LENGTH * RGBA)
                    digest.update(pixels[..., :3].tobytes())
                self.assertEqual(digest.hexdigest(), pin)

    # RTM Api_08
    def test_a_cipher_golden_reads_corrected_by_default_and_decoded_when_asked(self) -> None:
        # ReadTileCorrected_37.3 (amended 2026-12-06): read_tile applies the slide's cipher through ONNX Runtime
        # by default, and says so; DECODED returns the tile as its codec decodes it.
        slide = self.open("cipher/grid_8x8.av1.cpu.iris")
        corrected, info = slide.read_tile(TOP_LAYER, 0)
        decoded, decoded_info = slide.read_tile(TOP_LAYER, 0, correction=Slide.TileCorrection.DECODED)
        self.assertEqual(info.correction, Slide.TileCorrection.CIPHER)
        self.assertEqual(decoded_info.correction, Slide.TileCorrection.DECODED)
        self.assertEqual(slide.get_tile_read_info(TOP_LAYER, 0).correction, Slide.TileCorrection.CIPHER)
        self.assertNotEqual(corrected.tobytes(), decoded.tobytes())
        self.assertTrue((corrected[..., 3] == decoded[..., 3]).all())   # the cipher corrects color alone; alpha is read as decoded

    def test_a_named_focal_plane_is_read_and_reported(self) -> None:
        slide = self.open("iris/grid_8x8_z5.av1.iris")
        planes = [slide.read_tile(TOP_LAYER, 0, z) for z in range(STACK)]
        self.assertEqual([info.z_plane for _, info in planes], list(range(STACK)))
        self.assertEqual({info.z_planes for _, info in planes}, {STACK})
        self.assertEqual(len({pixels.tobytes() for pixels, _ in planes}), STACK)
        self.assertEqual(slide.get_tile_read_info(TOP_LAYER, 0).z_plane, STACK // 2)

    def test_the_global_index_counts_the_layers_before(self) -> None:
        slide = self.open("iris/grid_8x8.jpeg.iris")
        below = 1 + 2 * 2 + 4 * 4   # the three lower layers' tiles
        self.assertEqual(slide.get_tile_read_info(TOP_LAYER, 5).global_index, below + 5)

    def test_a_tile_that_cannot_be_read_raises_naming_why(self) -> None:
        slide = self.open("iris/grid_8x8_z5.av1.iris")
        with self.assertRaisesRegex(RuntimeError, "focal plane 5"):
            slide.read_tile(TOP_LAYER, 0, STACK)
        with self.assertRaisesRegex(RuntimeError, "layer 9"):
            slide.read_tile(9, 0)
        with self.assertRaisesRegex(RuntimeError, "outside layer 3"):
            slide.read_slide_tile(TOP_LAYER, 99, 0)

    def test_threads_reading_at_once_read_what_one_thread_reads(self) -> None:
        slide = self.open("iris/grid_8x8.av1.iris")
        alone = [slide.read_tile(TOP_LAYER, tile)[0].tobytes() for tile in range(TILES)]
        differ: list[int] = []

        def read_all() -> None:
            differ.append(sum(slide.read_tile(TOP_LAYER, tile)[0].tobytes() != alone[tile] for tile in range(TILES)))

        threads = [threading.Thread(target=read_all) for _ in range(4)]
        for thread in threads:
            thread.start()
        for thread in threads:
            thread.join()
        self.assertEqual(differ, [0, 0, 0, 0])

    # RTM Api_07
    def test_a_tile_is_got_as_the_file_stores_it(self) -> None:
        for name, planes in (("iris/grid_8x8.jpeg.iris", 1), ("iris/grid_8x8_z5.av1.iris", STACK)):
            with self.subTest(slide=name):
                slide = self.open(name)
                stream, info = slide.get_tile(TOP_LAYER, 5)
                self.assertIsInstance(stream, bytes)
                self.assertEqual(len(stream), info.bytes)
                self.assertNotEqual(info.bytes, LENGTH * LENGTH * RGBA)   # still encoded
                read = slide.get_tile_read_info(TOP_LAYER, 5)
                self.assertEqual((info.length, info.encoding, info.z_planes, info.scale, info.global_index),
                                 (read.length, read.encoding, read.z_planes, read.scale, read.global_index))
                self.assertEqual(info.z_planes, planes)
        jpeg, _ = self.open("iris/grid_8x8.jpeg.iris").get_tile(TOP_LAYER, 0)
        self.assertEqual(jpeg[:2], b"\xff\xd8")   # a JPEG stream's start-of-image marker
        with self.assertRaisesRegex(RuntimeError, "layer 9"):
            self.open("iris/grid_8x8.jpeg.iris").get_tile(9, 0)

    def test_channels_are_red_green_blue_at_the_tile_length(self) -> None:
        slide = self.open("iris/grid_8x8.jpeg.iris")
        rgba, _ = slide.read_tile(TOP_LAYER, 0)
        channels = slide.read_slide_tile_channels(TOP_LAYER, 0)
        self.assertEqual(channels.shape, (3, LENGTH, LENGTH))
        self.assertTrue((channels[0] == rgba[..., 0]).all() and (channels[2] == rgba[..., 2]).all())


if __name__ == "__main__":
    unittest.main()
