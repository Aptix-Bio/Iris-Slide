# RTM Api_04, Bindings_01, Decode_11
"""Iris.Slide's tile reads (TileRead_12.6, decided 2026-11-28), against the installed module.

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
    "iris/grid_8x8.av1.iris": "6077fd2abd013b1ff975cb3b436a59bbb6ada5ab9711f1df981b3b0e6a8b43bb",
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

    def test_channels_are_red_green_blue_at_the_tile_length(self) -> None:
        slide = self.open("iris/grid_8x8.jpeg.iris")
        rgba, _ = slide.read_tile(TOP_LAYER, 0)
        channels = slide.read_slide_tile_channels(TOP_LAYER, 0)
        self.assertEqual(channels.shape, (3, LENGTH, LENGTH))
        self.assertTrue((channels[0] == rgba[..., 0]).all() and (channels[2] == rgba[..., 2]).all())

    def test_rgb8_is_rgba8_without_alpha_and_a_block_layout_is_refused_for_a_jpeg_tile(self) -> None:
        slide = self.open("iris/grid_8x8.jpeg.iris")
        rgba, _ = slide.read_tile(TOP_LAYER, 0)
        rgb, info = slide.read_tile(TOP_LAYER, 0, layout=Slide.TileLayout.RGB8)
        self.assertEqual(rgb.shape, (LENGTH, LENGTH, 3))
        self.assertEqual(info.layout, Slide.TileLayout.RGB8)
        self.assertEqual(info.bytes, LENGTH * LENGTH * 3)
        self.assertTrue((rgb == rgba[..., :3]).all())
        for layout in (Slide.TileLayout.ASTC_4X4, Slide.TileLayout.BC7):
            with self.subTest(layout=layout.name), self.assertRaisesRegex(RuntimeError, f"layout {layout.name}"):
                slide.get_tile_read_info(TOP_LAYER, 0, layout=layout)


if __name__ == "__main__":
    unittest.main()
