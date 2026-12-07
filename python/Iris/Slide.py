"""
Slide submodule that provides access to Iris Encoded Slide Files.
This module re-exports the Slide functionality from the main Iris C++ extension.
"""

# Import the core module directly
from .iris_core import Slide as _slide_module

# Re-export the Slide functionality
AssociatedImageEncoding = _slide_module.AssociatedImageEncoding
AssociatedImageInfo = _slide_module.AssociatedImageInfo
Attributes = _slide_module.Attributes
CipherAppendInfo = _slide_module.CipherAppendInfo
CipherInfo = _slide_module.CipherInfo
CipherStream = _slide_module.CipherStream
ClinicalEncoding = _slide_module.ClinicalEncoding
ClinicalStreamInfo = _slide_module.ClinicalStreamInfo
CodebookDtype = _slide_module.CodebookDtype
CodebookRole = _slide_module.CodebookRole
Context = _slide_module.Context
Encoding = _slide_module.Encoding
FetchRequest = _slide_module.FetchRequest
Metadata = _slide_module.Metadata
MetadataType = _slide_module.MetadataType
ModelContract = _slide_module.ModelContract
Phantom = _slide_module.Phantom
Slide = _slide_module.Slide
SlideInfo = _slide_module.SlideInfo
TileGetInfo = _slide_module.TileGetInfo
TileIndicesInfo = _slide_module.TileIndicesInfo
TileReadInfo = _slide_module.TileReadInfo
append_cipher = _slide_module.append_cipher
create_phantom = _slide_module.create_phantom
fetch_missing = _slide_module.fetch_missing
get_codec_version = _slide_module.get_codec_version
get_phantom_slide = _slide_module.get_phantom_slide
get_slide_phantom = _slide_module.get_slide_phantom
open_remote_slide = _slide_module.open_remote_slide
open_slide = _slide_module.open_slide
validate_slide_path = _slide_module.validate_slide_path

__all__ = [
    'AssociatedImageEncoding',
    'AssociatedImageInfo', 
    'Attributes',
    'CipherAppendInfo',
    'CipherInfo',
    'CipherStream',
    'ClinicalEncoding',
    'ClinicalStreamInfo',
    'CodebookDtype',
    'CodebookRole',
    'Context',
    'Encoding',
    'FetchRequest',
    'Metadata',
    'MetadataType',
    'ModelContract',
    'Phantom',
    'Slide',
    'SlideInfo',
    'TileGetInfo',
    'TileIndicesInfo',
    'TileReadInfo',
    'append_cipher',
    'create_phantom',
    'fetch_missing',
    'get_codec_version',
    'get_phantom_slide',
    'get_slide_phantom',
    'open_remote_slide',
    'open_slide',
    'validate_slide_path'
]
