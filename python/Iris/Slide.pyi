"""
Slide submodule that provides access to Iris Encoded Slide Files.
This module re-exports the Slide functionality from the main Iris C++ extension.
"""
from Iris.iris_core import Slide as _slide_module
from Iris.iris_core.Slide import AssociatedImageEncoding
from Iris.iris_core.Slide import AssociatedImageInfo
from Iris.iris_core.Slide import Attributes
from Iris.iris_core.Slide import CipherAppendInfo
from Iris.iris_core.Slide import CipherInfo
from Iris.iris_core.Slide import CipherStream
from Iris.iris_core.Slide import ClinicalEncoding
from Iris.iris_core.Slide import ClinicalStreamInfo
from Iris.iris_core.Slide import CodebookDtype
from Iris.iris_core.Slide import CodebookRole
from Iris.iris_core.Slide import Context
from Iris.iris_core.Slide import Encoding
from Iris.iris_core.Slide import FetchRequest
from Iris.iris_core.Slide import Metadata
from Iris.iris_core.Slide import MetadataType
from Iris.iris_core.Slide import ModelContract
from Iris.iris_core.Slide import Phantom
from Iris.iris_core.Slide import Slide
from Iris.iris_core.Slide import SlideInfo
from Iris.iris_core.Slide import TileGetInfo
from Iris.iris_core.Slide import TileIndicesInfo
from Iris.iris_core.Slide import TileReadInfo
from Iris.iris_core.Slide import append_cipher
from Iris.iris_core.Slide import create_phantom
from Iris.iris_core.Slide import fetch_missing
from Iris.iris_core.Slide import get_codec_version
from Iris.iris_core.Slide import get_phantom_slide
from Iris.iris_core.Slide import get_slide_phantom
from Iris.iris_core.Slide import open_remote_slide
from Iris.iris_core.Slide import open_slide
from Iris.iris_core.Slide import validate_slide_path
from __future__ import annotations
__all__: list = ['AssociatedImageEncoding', 'AssociatedImageInfo', 'Attributes', 'CipherAppendInfo', 'CipherInfo', 'CipherStream', 'ClinicalEncoding', 'ClinicalStreamInfo', 'CodebookDtype', 'CodebookRole', 'Context', 'Encoding', 'FetchRequest', 'Metadata', 'MetadataType', 'ModelContract', 'Phantom', 'Slide', 'SlideInfo', 'TileGetInfo', 'TileIndicesInfo', 'TileReadInfo', 'append_cipher', 'create_phantom', 'fetch_missing', 'get_codec_version', 'get_phantom_slide', 'get_slide_phantom', 'open_remote_slide', 'open_slide', 'validate_slide_path']
