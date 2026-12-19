# Copyright (c) 2026 Aptix Bio
#
# RTM Testing_05
"""tools/decode_goldens/pick_window.py: the ranking of 9 x 9-frame windows by tissue.

DecodeGoldens_30 (GoldenRecipe_30.8; RTM Testing_05). The ranking is run on a synthetic tissue map, a share of tissue
per frame: an even background with one block of denser tissue, so the best window, the order of
its runners-up and the tie between them are known. Decoding frames is the codec's part and is not
run here.
Run: python3 -m unittest discover -s tools/tests
"""

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))

from decode_goldens import RecipeError  # noqa: E402
from decode_goldens.pick_window import WINDOW, Window, decode_square, distance, rank_windows, report  # noqa: E402

_GRID = 40                 # frames across and down
_CENTER = (20, 20)
_RADIUS = 3
_BACKGROUND = 0.5          # the share of tissue in every frame but the block's
_DENSE = 0.9               # the block's
_BLOCK = (15, 14)          # the block's top-left frame; it is one window's size


def _tissue() -> dict[tuple[int, int], float]:
    columns, rows = decode_square(_CENTER, _RADIUS, _GRID, _GRID)
    tissue = {(x, y): _BACKGROUND for y in rows for x in columns}
    for y in range(_BLOCK[1], _BLOCK[1] + WINDOW):
        for x in range(_BLOCK[0], _BLOCK[0] + WINDOW):
            tissue[(x, y)] = _DENSE
    return tissue


class Ranking(unittest.TestCase):
    def test_the_window_on_the_block_ranks_first(self) -> None:
        best = rank_windows(_tissue(), _CENTER, _RADIUS)[0]
        self.assertEqual((best.x, best.y), _BLOCK)
        self.assertEqual(best.least, _DENSE)
        self.assertAlmostEqual(best.mean, _DENSE, places=12)

    def test_runners_up_rank_by_mean_then_tie_by_the_larger_column_and_row(self) -> None:
        # The four windows one frame off the block each hold 72 of its frames; they tie on the
        # least and the mean, and the larger column, then the larger row, ranks first.
        ranked = rank_windows(_tissue(), _CENTER, _RADIUS)
        self.assertEqual([(window.x, window.y) for window in ranked[1:5]], [(16, 14), (15, 15), (15, 13), (14, 14)])
        expected = (72 * _DENSE + 9 * _BACKGROUND) / (WINDOW * WINDOW)
        for window in ranked[1:5]:
            self.assertEqual(window.least, _BACKGROUND)
            self.assertAlmostEqual(window.mean, expected, places=12)
            self.assertEqual(window.mean, ranked[1].mean)

    def test_every_window_within_the_radius_is_ranked_once(self) -> None:
        # Window origins run from the center minus radius plus a half window to the center plus
        # radius minus a half window, exclusive: 2 x radius on each axis.
        ranked = rank_windows(_tissue(), _CENTER, _RADIUS)
        origins = {(window.x, window.y) for window in ranked}
        span = range(_CENTER[0] - _RADIUS - WINDOW // 2, _CENTER[0] + _RADIUS - WINDOW // 2)
        self.assertEqual(len(ranked), len(origins))
        self.assertEqual(origins, {(x, y) for y in span for x in span})

    def test_the_decode_square_is_the_frames_the_windows_read(self) -> None:
        columns, rows = decode_square(_CENTER, _RADIUS, _GRID, _GRID)
        read = set()
        for window in rank_windows(_tissue(), _CENTER, _RADIUS):
            read |= {(x, y) for y in range(window.y, window.y + WINDOW) for x in range(window.x, window.x + WINDOW)}
        self.assertEqual(read, {(x, y) for y in rows for x in columns})

    def test_a_square_past_the_grid_is_refused_naming_it(self) -> None:
        with self.assertRaisesRegex(RecipeError, r"frames -2\.\.11 across and -2\.\.11 down, .* 40 x 40"):
            decode_square((5, 5), _RADIUS, _GRID, _GRID)

    def test_a_radius_below_one_is_refused_naming_it(self) -> None:
        with self.assertRaisesRegex(RecipeError, "radius 0"):
            decode_square(_CENTER, 0, _GRID, _GRID)

    def test_a_frame_missing_from_the_map_fails_naming_it(self) -> None:
        tissue = _tissue()
        del tissue[(_BLOCK[0], _BLOCK[1])]
        with self.assertRaisesRegex(RecipeError, rf"frame \({_BLOCK[0]}, {_BLOCK[1]}\) has no share of tissue"):
            rank_windows(tissue, _CENTER, _RADIUS)


class Report(unittest.TestCase):
    def test_the_report_names_the_grid_and_each_window_with_its_distance(self) -> None:
        ranked = [Window(1.0, 1.0, 36, 26), Window(0.875, 0.9901234, 37, 26)]
        # A window's distance is from its center frame, 4 frames in from its origin.
        self.assertEqual(distance(ranked[0], (58, 63)), 18 + 33)
        self.assertEqual(report(117, 126, (58, 63), ranked), [
            "grid 117 x 126, center frame (58, 63)",
            "  window at frame (36, 26): least tissue 1.00, mean 1.00, distance 51",
            "  window at frame (37, 26): least tissue 0.88, mean 0.99, distance 50",
        ])

    def test_the_report_shows_the_five_best(self) -> None:
        ranked = rank_windows(_tissue(), _CENTER, _RADIUS)
        self.assertEqual(len(report(_GRID, _GRID, _CENTER, ranked)), 1 + 5)


if __name__ == "__main__":
    unittest.main()
