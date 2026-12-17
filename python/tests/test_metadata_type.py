# Copyright (c) 2026 Aptix Bio
#
# RTM Bindings_01
"""Iris.Slide's MetadataType, against the installed module: every attribute format IFE defines is
bound at IFE's value, METADATA_FREE_TEXT among them (bound after the cipher work's third
pre-review)."""
import unittest

from Iris import Slide

# IFE's metadata_formats values (the Iris File Extension's specification, ife_constants.json), the
# numbers a slide stores, so each binding is checked against the format's own value.
IFE_METADATA_FORMATS = {
    "METADATA_UNDEFINED": 0,
    "METADATA_I2S": 1,
    "METADATA_DICOM": 2,
    "METADATA_FREE_TEXT": 3,
}


class MetadataTypeTest(unittest.TestCase):
    def test_every_format_is_bound_at_ifes_value(self) -> None:
        for name, value in IFE_METADATA_FORMATS.items():
            with self.subTest(name=name):
                self.assertEqual(int(getattr(Slide.MetadataType, name)), value)


if __name__ == "__main__":
    unittest.main()
