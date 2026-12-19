# Copyright (c) 2026 Aptix Bio
#
# RTM Testing_05
"""tools/decode_goldens: the sources' Z-stack, their UIDs, the frame grid, the HTJ2K options and the
converter's paths.

DecodeGoldens_30 (GoldenRecipe_30.8; RTM Testing_05). The parts that need no codec: each focal plane's blur and drift
and where it is cut from the padded window, the UIDs that make the sources' bytes repeat (held
against the UIDs of the pinned sources), the TILED_FULL frame order, the HTJ2K settings the
converter and the stack share, and where the converter writes each file.
Run: python3 -m unittest discover -s tools/tests
"""

import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))

from decode_goldens import RecipeError  # noqa: E402
from decode_goldens.convert import source_pairs  # noqa: E402
from decode_goldens.dicom_frames import FrameGrid, frames_to_cover  # noqa: E402
from decode_goldens.htj2k import Htj2kOptions, Refused, TransferSyntax, options_for, resolutions_for  # noqa: E402
from decode_goldens.make_sources import (  # noqa: E402
    SIDE, STACK, STACK_SPACING_MM, STUDY, UID_LENGTH, crop_origin, derived_uid, stack_margin)

# The UIDs of the pinned sources (tests/decode_goldens.cmake), as their headers hold them.
_PINNED_UIDS = {
    ("grid_8x8", "sop"): "1.2.826.0.1.3680043.8.498.85100619074643194774329473595158692697",
    ("grid_8x8", "series"): "1.2.826.0.1.3680043.8.498.62193264106441386359297162895182852673",
    ("grid_8x8_z5", "sop"): "1.2.826.0.1.3680043.8.498.11716224515698624511410843830921214236",
    ("grid_8x8_z5", "series"): "1.2.826.0.1.3680043.8.498.13083034067670631100251775370305539716",
    (STUDY,): "1.2.826.0.1.3680043.8.498.29718917658704493531288475045028091329",
}


class Stack(unittest.TestCase):
    def test_five_planes_in_z_order_in_focus_at_z_0_alone(self) -> None:
        self.assertEqual([plane.z for plane in STACK], [-2, -1, 0, 1, 2])
        self.assertEqual([plane.sigma for plane in STACK], [2.0, 1.0, 0.0, 0.6, 1.4])
        self.assertEqual([plane.z for plane in STACK if plane.sigma == 0], [0])

    def test_each_plane_drifts_by_its_own_amount(self) -> None:
        self.assertEqual([plane.drift for plane in STACK], [(-6, 4), (-3, 2), (0, 0), (2, -3), (5, -5)])

    def test_no_plane_mirrors_its_opposite(self) -> None:
        # A stack blurred alike either side of focus has planes -k and +k alike and passes a
        # reversed Z order; here each differs from its opposite in both blur and drift.
        by_z = {plane.z: plane for plane in STACK}
        for k in (1, 2):
            with self.subTest(k=k):
                self.assertNotEqual(by_z[-k].sigma, by_z[k].sigma)
                self.assertNotEqual(by_z[-k].drift, by_z[k].drift)
        self.assertEqual(len({(plane.sigma, plane.drift) for plane in STACK}), len(STACK))

    def test_each_plane_is_cut_from_the_padded_window_at_its_drift(self) -> None:
        # The window is padded by the largest drift on every side; a plane is the window-sized cut
        # whose content sits moved by (dx, dy): it starts at row margin - dy, column margin - dx.
        margin = stack_margin()
        self.assertEqual(margin, 6)
        self.assertEqual([crop_origin(plane, margin) for plane in STACK], [(2, 12), (4, 9), (6, 6), (9, 4), (11, 1)])
        for plane in STACK:
            row, column = crop_origin(plane, margin)
            self.assertTrue(0 <= row <= 2 * margin and 0 <= column <= 2 * margin)

    def test_the_planes_are_a_micron_apart(self) -> None:
        self.assertEqual(STACK_SPACING_MM, 0.001)


class Uids(unittest.TestCase):
    def test_the_uids_are_the_pinned_sources(self) -> None:
        for parts, uid in _PINNED_UIDS.items():
            with self.subTest(parts=parts):
                self.assertEqual(derived_uid(*parts), uid)

    def test_the_uids_repeat_differ_by_name_and_role_and_are_valid(self) -> None:
        uids = [derived_uid(*parts) for parts in _PINNED_UIDS]
        self.assertEqual(uids, [derived_uid(*parts) for parts in _PINNED_UIDS])
        self.assertEqual(len(set(uids)), len(uids))
        for uid in uids:
            self.assertLessEqual(len(uid), UID_LENGTH)
            self.assertTrue(all(component.isdigit() for component in uid.split(".")), uid)


class Grid(unittest.TestCase):
    def test_nine_frames_of_240_cover_the_window(self) -> None:
        self.assertEqual(SIDE, 2048)
        self.assertEqual(frames_to_cover(SIDE, 240), 9)
        self.assertEqual(frames_to_cover(SIDE, 256), 8)

    def test_frames_run_row_major_plane_after_plane(self) -> None:
        grid = FrameGrid(across=3, down=2, planes=2)
        self.assertEqual([grid.index(p, x, y) for p in range(2) for y in range(2) for x in range(3)], list(range(12)))

    def test_a_frame_outside_the_grid_is_refused_naming_it(self) -> None:
        grid = FrameGrid(across=3, down=2, planes=1)
        for plane, x, y in ((0, 3, 0), (0, 0, 2), (0, -1, 0), (1, 0, 0)):
            with self.subTest(plane=plane, x=x, y=y), self.assertRaisesRegex(RecipeError, rf"frame \({x}, {y}\) of plane {plane}"):
                grid.index(plane, x, y)


class Htj2k(unittest.TestCase):
    def test_rpcl_options_are_those_both_steps_used(self) -> None:
        # The converter's options for a 240-pixel YBR_RCT frame of 8 bits, and the stack's: RPCL
        # order, TLM markers, and resolutions down to 64 pixels or fewer (DICOM PS3.5 10.18).
        options = options_for(TransferSyntax.HTJ2K_LOSSLESS_RPCL, "YBR_RCT", 8, 240, 240)
        self.assertEqual(options, Htj2kOptions(rgb=True, bits_stored=8, rpcl_resolutions=3))

    def test_plain_htj2k_has_no_rpcl_options(self) -> None:
        options = options_for(TransferSyntax.HTJ2K_LOSSLESS, "RGB", 8, 240, 240)
        self.assertEqual(options, Htj2kOptions(rgb=False, bits_stored=8, rpcl_resolutions=None))

    def test_monochrome_takes_no_color_transform(self) -> None:
        self.assertIsNone(options_for(TransferSyntax.HTJ2K_LOSSLESS, "MONOCHROME2", 16, 512, 512).rgb)

    def test_resolutions_reach_64_pixels(self) -> None:
        self.assertEqual([resolutions_for(side, side) for side in (1, 64, 65, 128, 240, 256, 257)], [1, 1, 2, 2, 3, 3, 4])
        self.assertEqual(resolutions_for(240, 1024), 5)

    def test_a_photometric_with_no_lossless_form_is_refused_naming_it(self) -> None:
        with self.assertRaisesRegex(Refused, "PALETTE COLOR"):
            options_for(TransferSyntax.HTJ2K_LOSSLESS_RPCL, "PALETTE COLOR", 8, 240, 240)

    def test_a_syntax_other_than_htj2k_is_refused_naming_it(self) -> None:
        with self.assertRaisesRegex(Refused, r"1\.2\.840\.10008\.1\.2\.4\.90"):
            options_for(TransferSyntax.JPEG_2000_LOSSLESS, "YBR_RCT", 8, 240, 240)


class ConverterPaths(unittest.TestCase):
    def test_each_dcm_keeps_its_path_under_the_sources_common_parent(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder).resolve()
            series = [root / "J2K" / "1.2.3", root / "J2K" / "4.5.6"]
            for path in (series[0] / "a.dcm", series[1] / "deep" / "b.dcm", series[1] / "notes.txt"):
                path.parent.mkdir(parents=True, exist_ok=True)
                path.touch()
            output = root / "HTJ2K"
            self.assertEqual(source_pairs(series, output), [
                (series[0] / "a.dcm", output / "1.2.3" / "a.dcm"),
                (series[1] / "deep" / "b.dcm", output / "4.5.6" / "deep" / "b.dcm"),
            ])
            self.assertEqual(source_pairs([series[0] / "a.dcm"], output), [(series[0] / "a.dcm", output / "a.dcm")])
            self.assertEqual(source_pairs([series[1] / "notes.txt"], output), [])


if __name__ == "__main__":
    unittest.main()
