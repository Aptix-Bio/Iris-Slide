"""
This is the Slide submodule that allows access to Iris Encoded Slide Files
"""
import Iris.Iris
from __future__ import annotations
import numpy
import numpy.typing
import typing
__all__ = ['AssociatedImageEncoding', 'AssociatedImageInfo', 'Attributes', 'Context', 'Encoding', 'Metadata', 'MetadataType', 'Slide', 'SlideInfo', 'TileLayout', 'TileReadInfo', 'get_codec_version', 'open_slide', 'validate_slide_path']
class AssociatedImageEncoding:
    """
    Members:
    
      IMAGE_ENCODING_UNDEFINED
    
      IMAGE_ENCODING_PNG
    
      IMAGE_ENCODING_JPEG
    
      IMAGE_ENCODING_AVIF
    
      IMAGE_ENCODING_DEFAULT
    """
    IMAGE_ENCODING_AVIF: typing.ClassVar[AssociatedImageEncoding]  # value = <AssociatedImageEncoding.IMAGE_ENCODING_AVIF: 3>
    IMAGE_ENCODING_DEFAULT: typing.ClassVar[AssociatedImageEncoding]  # value = <AssociatedImageEncoding.IMAGE_ENCODING_JPEG: 2>
    IMAGE_ENCODING_JPEG: typing.ClassVar[AssociatedImageEncoding]  # value = <AssociatedImageEncoding.IMAGE_ENCODING_JPEG: 2>
    IMAGE_ENCODING_PNG: typing.ClassVar[AssociatedImageEncoding]  # value = <AssociatedImageEncoding.IMAGE_ENCODING_PNG: 1>
    IMAGE_ENCODING_UNDEFINED: typing.ClassVar[AssociatedImageEncoding]  # value = <AssociatedImageEncoding.IMAGE_ENCODING_UNDEFINED: 0>
    __members__: typing.ClassVar[dict[str, AssociatedImageEncoding]]  # value = {'IMAGE_ENCODING_UNDEFINED': <AssociatedImageEncoding.IMAGE_ENCODING_UNDEFINED: 0>, 'IMAGE_ENCODING_PNG': <AssociatedImageEncoding.IMAGE_ENCODING_PNG: 1>, 'IMAGE_ENCODING_JPEG': <AssociatedImageEncoding.IMAGE_ENCODING_JPEG: 2>, 'IMAGE_ENCODING_AVIF': <AssociatedImageEncoding.IMAGE_ENCODING_AVIF: 3>, 'IMAGE_ENCODING_DEFAULT': <AssociatedImageEncoding.IMAGE_ENCODING_JPEG: 2>}
    def __eq__(self, other: typing.Any) -> bool:
        ...
    def __getstate__(self) -> int:
        ...
    def __hash__(self) -> int:
        ...
    def __index__(self) -> int:
        ...
    def __init__(self, value: int) -> None:
        ...
    def __int__(self) -> int:
        ...
    def __ne__(self, other: typing.Any) -> bool:
        ...
    def __repr__(self) -> str:
        ...
    def __setstate__(self, state: int) -> None:
        ...
    def __str__(self) -> str:
        ...
    @property
    def name(self) -> str:
        ...
    @property
    def value(self) -> int:
        ...
class AssociatedImageInfo:
    @property
    def encoding(self) -> AssociatedImageEncoding:
        ...
    @property
    def height(self) -> int:
        ...
    @property
    def image_label(self) -> str:
        ...
    @property
    def source_format(self) -> Iris.Iris.Format:
        ...
    @property
    def width(self) -> int:
        ...
class Attributes:
    def __contains__(self, arg0: str) -> bool:
        ...
    def __getitem__(self, key: str) -> str:
        """
        Return the slide attribute value associated with the provided key/token
        """
    def __iter__(self) -> typing.Iterator[str]:
        ...
    def __len__(self) -> int:
        ...
    def __repr__(self) -> str:
        ...
    @property
    def type(self) -> MetadataType:
        ...
    @property
    def version(self) -> int:
        ...
class Context:
    """
    Iris Slide Context helper class used for access to GPU encoding and decoding methods. Use of a context is most beneficial when encoding or decoding multiple files as it can optimize and orchistrate an encoding queue.
    """
class Encoding:
    """
    Members:
    
      TILE_ENCODING_UNDEFINED
    
      TILE_ENCODING_JPEG
    
      TILE_ENCODING_AV1
    
      TILE_ENCODING_UASTC
    
      TILE_ENCODING_XUASTC
    
      TILE_ENCODING_IRIS
    
      TILE_ENCODING_DEFAULT
    """
    TILE_ENCODING_AV1: typing.ClassVar[Encoding]  # value = <Encoding.TILE_ENCODING_AV1: 3>
    TILE_ENCODING_DEFAULT: typing.ClassVar[Encoding]  # value = <Encoding.TILE_ENCODING_JPEG: 2>
    TILE_ENCODING_IRIS: typing.ClassVar[Encoding]  # value = <Encoding.TILE_ENCODING_IRIS: 1>
    TILE_ENCODING_JPEG: typing.ClassVar[Encoding]  # value = <Encoding.TILE_ENCODING_JPEG: 2>
    TILE_ENCODING_UASTC: typing.ClassVar[Encoding]  # value = <Encoding.TILE_ENCODING_UASTC: 4>
    TILE_ENCODING_UNDEFINED: typing.ClassVar[Encoding]  # value = <Encoding.TILE_ENCODING_UNDEFINED: 0>
    TILE_ENCODING_XUASTC: typing.ClassVar[Encoding]  # value = <Encoding.TILE_ENCODING_XUASTC: 5>
    __members__: typing.ClassVar[dict[str, Encoding]]  # value = {'TILE_ENCODING_UNDEFINED': <Encoding.TILE_ENCODING_UNDEFINED: 0>, 'TILE_ENCODING_JPEG': <Encoding.TILE_ENCODING_JPEG: 2>, 'TILE_ENCODING_AV1': <Encoding.TILE_ENCODING_AV1: 3>, 'TILE_ENCODING_UASTC': <Encoding.TILE_ENCODING_UASTC: 4>, 'TILE_ENCODING_XUASTC': <Encoding.TILE_ENCODING_XUASTC: 5>, 'TILE_ENCODING_IRIS': <Encoding.TILE_ENCODING_IRIS: 1>, 'TILE_ENCODING_DEFAULT': <Encoding.TILE_ENCODING_JPEG: 2>}
    def __eq__(self, other: typing.Any) -> bool:
        ...
    def __getstate__(self) -> int:
        ...
    def __hash__(self) -> int:
        ...
    def __index__(self) -> int:
        ...
    def __init__(self, value: int) -> None:
        ...
    def __int__(self) -> int:
        ...
    def __ne__(self, other: typing.Any) -> bool:
        ...
    @typing.overload
    def __repr__(self) -> str:
        ...
    @typing.overload
    def __repr__(self) -> str:
        ...
    def __setstate__(self, state: int) -> None:
        ...
    def __str__(self) -> str:
        ...
    @property
    def name(self) -> str:
        ...
    @property
    def value(self) -> int:
        ...
class Metadata:
    """
    Slide metadata containing information about the Iris File Extension slide file
    """
    def __repr__(self) -> str:
        ...
    @property
    def annotation_groups(self) -> set[str]:
        ...
    @property
    def annotations(self) -> set[int]:
        ...
    @property
    def associated_images(self) -> set[str]:
        ...
    @property
    def attributes(self) -> Attributes:
        ...
    @property
    def codec_version(self) -> Iris.Iris.Version:
        ...
    @property
    def icc_profile(self) -> str:
        ...
    @property
    def magnification(self) -> float:
        ...
    @property
    def microns_per_pixel(self) -> float:
        ...
class MetadataType:
    """
    Members:
    
      METADATA_UNDEFINED
    
      METADATA_I2S
    
      METADATA_DICOM
    """
    METADATA_DICOM: typing.ClassVar[MetadataType]  # value = <MetadataType.METADATA_DICOM: 2>
    METADATA_I2S: typing.ClassVar[MetadataType]  # value = <MetadataType.METADATA_I2S: 1>
    METADATA_UNDEFINED: typing.ClassVar[MetadataType]  # value = <MetadataType.METADATA_UNDEFINED: 0>
    __members__: typing.ClassVar[dict[str, MetadataType]]  # value = {'METADATA_UNDEFINED': <MetadataType.METADATA_UNDEFINED: 0>, 'METADATA_I2S': <MetadataType.METADATA_I2S: 1>, 'METADATA_DICOM': <MetadataType.METADATA_DICOM: 2>}
    def __eq__(self, other: typing.Any) -> bool:
        ...
    def __getstate__(self) -> int:
        ...
    def __hash__(self) -> int:
        ...
    def __index__(self) -> int:
        ...
    def __init__(self, value: int) -> None:
        ...
    def __int__(self) -> int:
        ...
    def __ne__(self, other: typing.Any) -> bool:
        ...
    @typing.overload
    def __repr__(self) -> str:
        ...
    @typing.overload
    def __repr__(self) -> str:
        ...
    def __setstate__(self, state: int) -> None:
        ...
    def __str__(self) -> str:
        ...
    @property
    def name(self) -> str:
        ...
    @property
    def value(self) -> int:
        ...
class Slide:
    """
    Iris Slide Slide (distinct from Iris Core Slide, loader class) is a light-weight wrapper around a whole slide image file used to access slide information and raw image data
    """
    def get_associated_image_info(self, image_label: str) -> tuple[Iris.Iris.Result, AssociatedImageInfo]:
        """
        Return image information about an associated image such as label or thumbnail
        """
    def get_info(self) -> tuple[Iris.Iris.Result, SlideInfo]:
        ...
    def get_tile_read_info(self, layer: int = 0, tile: int = 0, z_plane: int | None = None, layout: TileLayout = TileLayout.RGBA8) -> TileReadInfo:
        """
        What read_tile would write, with nothing decoded
        """
    def read_associated_image(self, image_label: str) -> numpy.typing.NDArray[numpy.uint8]:
        """
        Return a pixel array containing an associated image such as a label or thubnail in R8G8B8A8 format [width,height,4] numpy array
        """
    @typing.overload
    def read_slide_tile(self, layer_index: int = 0, tile_index: int = 0) -> numpy.typing.NDArray[numpy.uint8]:
        ...
    @typing.overload
    def read_slide_tile(self, layer_index: int = 0, x_tile_index: int = 0, y_tile_index: int = 0) -> numpy.typing.NDArray[numpy.uint8]:
        ...
    def read_slide_tile_channels(self, layer_index: int = 0, tile_index: int = 0) -> numpy.typing.NDArray[numpy.uint8]:
        """
        The tile's red, green and blue as a [3, length, length] numpy array, length the slide's tile length
        """
    def read_tile(self, layer: int = 0, tile: int = 0, z_plane: int | None = None, layout: TileLayout = TileLayout.RGBA8) -> tuple[numpy.typing.NDArray[numpy.uint8], TileReadInfo]:
        """
        Decode one tile: its array in layout (RGBA8, [length, length, 4], unless another TileLayout is named: RGB8 [length, length, 3], or ASTC_4X4 or BC7 as [blocks down, blocks across, 16] bytes, which only a UASTC or XUASTC tile is transcoded to) and what the read wrote (TileReadInfo). z_plane names the focal plane, the AV1 stream's shown frame from 0 (Iris-Slide's encoder writes them in Z order); left out, the plane Iris-Slide shows. A tile that is not encoded gives an empty array and z_planes 0. Raises RuntimeError when the tile cannot be read.
        """
class SlideInfo:
    """
    Basic slide information that includes the version of Iris Slide used to encode the slide file, the slide extent, both in lowest resolution pixels and layers comprising number of 256 pixel tiles
    """
    def __repr__(self) -> str:
        ...
    @property
    def encoding(self) -> Encoding:
        ...
    @property
    def extent(self) -> Iris.Iris.Extent:
        ...
    @property
    def metadata(self) -> Metadata:
        ...
class TileLayout:
    """
    The layout a tile read writes: 8-bit RGB or RGBA pixels, or ASTC 4x4 or BC7 blocks of 16 bytes for each 4 x 4 pixels, which only a UASTC or XUASTC tile is transcoded to
    
    Members:
    
      RGB8
    
      RGBA8
    
      ASTC_4X4
    
      BC7
    """
    ASTC_4X4: typing.ClassVar[TileLayout]  # value = <TileLayout.ASTC_4X4: 2>
    BC7: typing.ClassVar[TileLayout]  # value = <TileLayout.BC7: 3>
    RGB8: typing.ClassVar[TileLayout]  # value = <TileLayout.RGB8: 0>
    RGBA8: typing.ClassVar[TileLayout]  # value = <TileLayout.RGBA8: 1>
    __members__: typing.ClassVar[dict[str, TileLayout]]  # value = {'RGB8': <TileLayout.RGB8: 0>, 'RGBA8': <TileLayout.RGBA8: 1>, 'ASTC_4X4': <TileLayout.ASTC_4X4: 2>, 'BC7': <TileLayout.BC7: 3>}
    def __eq__(self, other: typing.Any) -> bool:
        ...
    def __getstate__(self) -> int:
        ...
    def __hash__(self) -> int:
        ...
    def __index__(self) -> int:
        ...
    def __init__(self, value: int) -> None:
        ...
    def __int__(self) -> int:
        ...
    def __ne__(self, other: typing.Any) -> bool:
        ...
    def __repr__(self) -> str:
        ...
    def __setstate__(self, state: int) -> None:
        ...
    def __str__(self) -> str:
        ...
    @property
    def name(self) -> str:
        ...
    @property
    def value(self) -> int:
        ...
class TileReadInfo:
    """
    What a read of one tile wrote
    """
    @property
    def bytes(self) -> int:
        """
        The bytes of the tile in its layout; 0 for a tile that is not encoded
        """
    @property
    def encoding(self) -> Encoding:
        """
        The tile byte-stream's encoding
        """
    @property
    def global_index(self) -> int:
        """
        The global tile index
        """
    @property
    def layout(self) -> TileLayout:
        """
        The layout written, as asked
        """
    @property
    def length(self) -> int:
        """
        The tile length: pixels across and down
        """
    @property
    def scale(self) -> float:
        """
        The layer's SCALE as the file records it
        """
    @property
    def z_plane(self) -> int:
        """
        The focal plane read (asked for, for a tile not encoded)
        """
    @property
    def z_planes(self) -> int:
        """
        The focal planes the tile carries; 0 for a tile that is not encoded
        """
def get_codec_version() -> Iris.Iris.Version:
    """
    Get version of the Iris Slide module specifically, which is distinct from the overall Iris version (Iris.Core.get_version())
    """
def open_slide(file_path: str, codec_context: Context = None, write_access: bool = False) -> Slide:
    """
    Method to open a whole slide image file at the given file path with optional Iris Slide Context for efficiency and GPU optimizations as well as a write_access boolean flag request mutable access. Returns a NULL object on failure. For more information about failure, use validate_slide_path and examine the result.message
    """
def validate_slide_path(file_path: str) -> Iris.Iris.Result:
    """
    Method to validate a whole slide image file to assess if the file path can produce a valid Iris Slide Slide. Returns a Result with possible erorr message on failure
    """
