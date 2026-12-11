"""
This is the Slide submodule that allows access to Iris Encoded Slide Files
"""
import Iris.iris_core
from __future__ import annotations
import collections.abc
import numpy
import numpy.typing
import typing
__all__: list[str] = ['AssociatedImageEncoding', 'AssociatedImageInfo', 'Attributes', 'CipherAppendInfo', 'CipherInfo', 'CipherStream', 'ClinicalEncoding', 'ClinicalStreamInfo', 'CodebookDtype', 'CodebookRole', 'Context', 'Encoding', 'FetchRequest', 'Metadata', 'MetadataType', 'ModelContract', 'Slide', 'SlideInfo', 'TileCorrection', 'TileGetInfo', 'TileIndicesInfo', 'TileReadInfo', 'append_cipher', 'drain_on_received_callbacks', 'fetch_tiles', 'get_codec_version', 'open_remote_slide', 'open_slide', 'validate_slide_path', 'want_tiles']
class Encoding:
    """
    Members:
    
      TILE_ENCODING_UNDEFINED
    
      TILE_ENCODING_JPEG
    
      TILE_ENCODING_AV1
    
      TILE_ENCODING_IRIS
    
      TILE_ENCODING_DEFAULT
    """
    TILE_ENCODING_AV1: typing.ClassVar[Encoding]
    TILE_ENCODING_DEFAULT: typing.ClassVar[Encoding]
    TILE_ENCODING_IRIS: typing.ClassVar[Encoding]
    TILE_ENCODING_JPEG: typing.ClassVar[Encoding]
    TILE_ENCODING_UNDEFINED: typing.ClassVar[Encoding]
    __members__: typing.ClassVar[dict[str, Encoding]]
    @typing.overload
    def __eq__(self, other: Encoding) -> bool:
        ...
    @typing.overload
    def __eq__(self, other: typing.SupportsInt | typing.SupportsIndex) -> bool:
        ...
    @typing.overload
    def __eq__(self, other: typing.Any) -> bool:
        ...
    def __getstate__(self) -> int:
        ...
    def __hash__(self) -> int:
        ...
    def __index__(self) -> int:
        ...
    def __init__(self, value: typing.SupportsInt | typing.SupportsIndex) -> None:
        ...
    def __int__(self) -> int:
        ...
    @typing.overload
    def __ne__(self, other: Encoding) -> bool:
        ...
    @typing.overload
    def __ne__(self, other: typing.SupportsInt | typing.SupportsIndex) -> bool:
        ...
    @typing.overload
    def __ne__(self, other: typing.Any) -> bool:
        ...
    @typing.overload
    def __repr__(self) -> str:
        ...
    @typing.overload
    def __repr__(self) -> str:
        ...
    def __setstate__(self, state: typing.SupportsInt | typing.SupportsIndex) -> None:
        ...
    def __str__(self) -> str:
        ...
    @property
    def name(self) -> str:
        ...
    @property
    def value(self) -> int:
        ...
class MetadataType:
    """
    Members:
    
      METADATA_UNDEFINED
    
      METADATA_I2S
    
      METADATA_DICOM
    
      METADATA_FREE_TEXT
    """
    METADATA_DICOM: typing.ClassVar[MetadataType]
    METADATA_FREE_TEXT: typing.ClassVar[MetadataType]
    METADATA_I2S: typing.ClassVar[MetadataType]
    METADATA_UNDEFINED: typing.ClassVar[MetadataType]
    __members__: typing.ClassVar[dict[str, MetadataType]]
    @typing.overload
    def __eq__(self, other: MetadataType) -> bool:
        ...
    @typing.overload
    def __eq__(self, other: typing.SupportsInt | typing.SupportsIndex) -> bool:
        ...
    @typing.overload
    def __eq__(self, other: typing.Any) -> bool:
        ...
    def __getstate__(self) -> int:
        ...
    def __hash__(self) -> int:
        ...
    def __index__(self) -> int:
        ...
    def __init__(self, value: typing.SupportsInt | typing.SupportsIndex) -> None:
        ...
    def __int__(self) -> int:
        ...
    @typing.overload
    def __ne__(self, other: MetadataType) -> bool:
        ...
    @typing.overload
    def __ne__(self, other: typing.SupportsInt | typing.SupportsIndex) -> bool:
        ...
    @typing.overload
    def __ne__(self, other: typing.Any) -> bool:
        ...
    @typing.overload
    def __repr__(self) -> str:
        ...
    @typing.overload
    def __repr__(self) -> str:
        ...
    def __setstate__(self, state: typing.SupportsInt | typing.SupportsIndex) -> None:
        ...
    def __str__(self) -> str:
        ...
    @property
    def name(self) -> str:
        ...
    @property
    def value(self) -> int:
        ...
class Attributes:
    def __contains__(self, arg0: str) -> bool:
        ...
    def __getitem__(self, key: str) -> str:
        """
        Return the slide attribute value associated with the provided key/token
        """
    def __iter__(self) -> collections.abc.Iterator[str]:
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
    def codec_version(self) -> Iris.iris_core.Version:
        ...
    @property
    def icc_profile(self) -> bytes:
        """
        The slide's ICC colour profile as bytes, copied; empty for none
        """
    @property
    def magnification(self) -> float:
        ...
    @property
    def microns_per_pixel(self) -> float:
        ...
class SlideInfo:
    """
    Basic slide information that includes the version of Iris Slide used to encode the slide file, the slide extent, in pixels at the highest-resolution layer, and the layers comprising number of 256 pixel tiles
    """
    def __repr__(self) -> str:
        ...
    @property
    def encoding(self) -> Encoding:
        ...
    @property
    def extent(self) -> Iris.iris_core.Extent:
        ...
    @property
    def metadata(self) -> Metadata:
        ...
class AssociatedImageEncoding:
    """
    Members:
    
      IMAGE_ENCODING_UNDEFINED
    
      IMAGE_ENCODING_PNG
    
      IMAGE_ENCODING_JPEG
    
      IMAGE_ENCODING_AVIF
    
      IMAGE_ENCODING_DEFAULT
    """
    IMAGE_ENCODING_AVIF: typing.ClassVar[AssociatedImageEncoding]
    IMAGE_ENCODING_DEFAULT: typing.ClassVar[AssociatedImageEncoding]
    IMAGE_ENCODING_JPEG: typing.ClassVar[AssociatedImageEncoding]
    IMAGE_ENCODING_PNG: typing.ClassVar[AssociatedImageEncoding]
    IMAGE_ENCODING_UNDEFINED: typing.ClassVar[AssociatedImageEncoding]
    __members__: typing.ClassVar[dict[str, AssociatedImageEncoding]]
    @typing.overload
    def __eq__(self, other: AssociatedImageEncoding) -> bool:
        ...
    @typing.overload
    def __eq__(self, other: typing.SupportsInt | typing.SupportsIndex) -> bool:
        ...
    @typing.overload
    def __eq__(self, other: typing.Any) -> bool:
        ...
    def __getstate__(self) -> int:
        ...
    def __hash__(self) -> int:
        ...
    def __index__(self) -> int:
        ...
    def __init__(self, value: typing.SupportsInt | typing.SupportsIndex) -> None:
        ...
    def __int__(self) -> int:
        ...
    @typing.overload
    def __ne__(self, other: AssociatedImageEncoding) -> bool:
        ...
    @typing.overload
    def __ne__(self, other: typing.SupportsInt | typing.SupportsIndex) -> bool:
        ...
    @typing.overload
    def __ne__(self, other: typing.Any) -> bool:
        ...
    def __repr__(self) -> str:
        ...
    def __setstate__(self, state: typing.SupportsInt | typing.SupportsIndex) -> None:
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
    def source_format(self) -> Iris.iris_core.Format:
        ...
    @property
    def width(self) -> int:
        ...
class TileCorrection:
    """
    Members:
    
      CIPHER
    
      DECODED
    """
    CIPHER: typing.ClassVar[TileCorrection]
    DECODED: typing.ClassVar[TileCorrection]
    __members__: typing.ClassVar[dict[str, TileCorrection]]
    @typing.overload
    def __eq__(self, other: TileCorrection) -> bool:
        ...
    @typing.overload
    def __eq__(self, other: typing.Any) -> bool:
        ...
    def __getstate__(self) -> int:
        ...
    def __hash__(self) -> int:
        ...
    def __index__(self) -> int:
        ...
    def __init__(self, value: typing.SupportsInt | typing.SupportsIndex) -> None:
        ...
    def __int__(self) -> int:
        ...
    @typing.overload
    def __ne__(self, other: TileCorrection) -> bool:
        ...
    @typing.overload
    def __ne__(self, other: typing.Any) -> bool:
        ...
    def __repr__(self) -> str:
        ...
    def __setstate__(self, state: typing.SupportsInt | typing.SupportsIndex) -> None:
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
        The bytes of the pixels; 0 for a tile that is not encoded
        """
    @property
    def correction(self) -> TileCorrection:
        """
        Which form the read returns: CIPHER where it applied the slide's cipher, DECODED otherwise
        """
    @property
    def encoding(self) -> Encoding:
        """
        The tile byte-stream's encoding
        """
    @property
    def format(self) -> Iris.iris_core.Format:
        """
        The pixels' layout
        """
    @property
    def global_index(self) -> int:
        """
        The global tile index
        """
    @property
    def length(self) -> int:
        """
        The tile length: pixels across and down
        """
    @property
    def resident(self) -> bool:
        """
        False for a remote slide's tile its cache does not hold yet; the reads of a slide Iris.remote serves wait for it, so only a slide opened with a network_fn of the caller's returns it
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
class TileGetInfo:
    """
    What get_tile says of a tile, beside its stream
    """
    @property
    def bytes(self) -> int:
        """
        The stream's length in bytes; 0 for a tile that is not encoded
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
    def length(self) -> int:
        """
        The tile length: pixels across and down
        """
    @property
    def resident(self) -> bool:
        """
        As TileReadInfo.resident
        """
    @property
    def scale(self) -> float:
        """
        The layer's SCALE as the file records it
        """
    @property
    def z_planes(self) -> int:
        """
        The focal planes the stream carries; 0 for a tile that is not encoded
        """
class FetchRequest:
    """
    One range a remote slide asks a network function for, and its completion
    """
    def __buffer__(self, flags):
        """
        Return a buffer object that exposes the underlying memory of the object.
        """
    def __release_buffer__(self, buffer):
        """
        Release the buffer object that exposes the underlying memory of the object.
        """
    def complete(self, error: str | None = None) -> None:
        """
        Completes the request, once: with no error after destination is written, with the network function's error otherwise. Raises RuntimeError with what the check of the bytes refused, the error itself included; a request dropped uncompleted is asked for again
        """
    def on_received(self, received: typing.SupportsInt | typing.SupportsIndex) -> None:
        """
        Says the first received bytes of destination are written, as a network function reading the reply in pieces learns it: each tile whose bytes all lie within them is readable now, before the rest arrives. Call it any number of times before complete, the count never falling and at most size; one never called makes every tile readable in complete. Raises RuntimeError naming both counts for one that falls or passes size, and naming the tile for a tile frame refused, that tile alone asked for again
        """
    @property
    def destination(self) -> memoryview:
        """
        Where they go: a writable memoryview of exactly size bytes in the slide's cache, which keeps the request and the cache alive
        """
    @property
    def offset(self) -> int:
        """
        The first byte of the range to read
        """
    @property
    def size(self) -> int:
        """
        The bytes to read
        """
    @property
    def source(self) -> str:
        """
        The remote file as open_remote_slide named it
        """
    @property
    def tiles(self) -> int:
        """
        The encoded tiles a request carries; 0 for the opening's requests
        """
class ModelContract:
    """
    Members:
    
      MODEL_CONTRACT_UNDEFINED
    
      MODEL_CONTRACT_RGB_CORRECTIONS
    """
    MODEL_CONTRACT_RGB_CORRECTIONS: typing.ClassVar[ModelContract]
    MODEL_CONTRACT_UNDEFINED: typing.ClassVar[ModelContract]
    __members__: typing.ClassVar[dict[str, ModelContract]]
    @typing.overload
    def __eq__(self, other: ModelContract) -> bool:
        ...
    @typing.overload
    def __eq__(self, other: typing.Any) -> bool:
        ...
    def __getstate__(self) -> int:
        ...
    def __hash__(self) -> int:
        ...
    def __index__(self) -> int:
        ...
    def __init__(self, value: typing.SupportsInt | typing.SupportsIndex) -> None:
        ...
    def __int__(self) -> int:
        ...
    @typing.overload
    def __ne__(self, other: ModelContract) -> bool:
        ...
    @typing.overload
    def __ne__(self, other: typing.Any) -> bool:
        ...
    def __repr__(self) -> str:
        ...
    def __setstate__(self, state: typing.SupportsInt | typing.SupportsIndex) -> None:
        ...
    def __str__(self) -> str:
        ...
    @property
    def name(self) -> str:
        ...
    @property
    def value(self) -> int:
        ...
class CodebookRole:
    """
    Members:
    
      CODEBOOK_ROLE_UNDEFINED
    
      CODEBOOK_ROLE_ADDED_AFTER_MODEL
    """
    CODEBOOK_ROLE_ADDED_AFTER_MODEL: typing.ClassVar[CodebookRole]
    CODEBOOK_ROLE_UNDEFINED: typing.ClassVar[CodebookRole]
    __members__: typing.ClassVar[dict[str, CodebookRole]]
    @typing.overload
    def __eq__(self, other: CodebookRole) -> bool:
        ...
    @typing.overload
    def __eq__(self, other: typing.Any) -> bool:
        ...
    def __getstate__(self) -> int:
        ...
    def __hash__(self) -> int:
        ...
    def __index__(self) -> int:
        ...
    def __init__(self, value: typing.SupportsInt | typing.SupportsIndex) -> None:
        ...
    def __int__(self) -> int:
        ...
    @typing.overload
    def __ne__(self, other: CodebookRole) -> bool:
        ...
    @typing.overload
    def __ne__(self, other: typing.Any) -> bool:
        ...
    def __repr__(self) -> str:
        ...
    def __setstate__(self, state: typing.SupportsInt | typing.SupportsIndex) -> None:
        ...
    def __str__(self) -> str:
        ...
    @property
    def name(self) -> str:
        ...
    @property
    def value(self) -> int:
        ...
class CodebookDtype:
    """
    Members:
    
      CODEBOOK_DTYPE_UNDEFINED
    
      CODEBOOK_INT8
    
      CODEBOOK_FP16
    """
    CODEBOOK_DTYPE_UNDEFINED: typing.ClassVar[CodebookDtype]
    CODEBOOK_FP16: typing.ClassVar[CodebookDtype]
    CODEBOOK_INT8: typing.ClassVar[CodebookDtype]
    __members__: typing.ClassVar[dict[str, CodebookDtype]]
    @typing.overload
    def __eq__(self, other: CodebookDtype) -> bool:
        ...
    @typing.overload
    def __eq__(self, other: typing.Any) -> bool:
        ...
    def __getstate__(self) -> int:
        ...
    def __hash__(self) -> int:
        ...
    def __index__(self) -> int:
        ...
    def __init__(self, value: typing.SupportsInt | typing.SupportsIndex) -> None:
        ...
    def __int__(self) -> int:
        ...
    @typing.overload
    def __ne__(self, other: CodebookDtype) -> bool:
        ...
    @typing.overload
    def __ne__(self, other: typing.Any) -> bool:
        ...
    def __repr__(self) -> str:
        ...
    def __setstate__(self, state: typing.SupportsInt | typing.SupportsIndex) -> None:
        ...
    def __str__(self) -> str:
        ...
    @property
    def name(self) -> str:
        ...
    @property
    def value(self) -> int:
        ...
class CipherStream:
    """
    Members:
    
      CIPHER_STREAM_UNDEFINED
    
      CIPHER_STREAM_VQ_INDICES
    """
    CIPHER_STREAM_UNDEFINED: typing.ClassVar[CipherStream]
    CIPHER_STREAM_VQ_INDICES: typing.ClassVar[CipherStream]
    __members__: typing.ClassVar[dict[str, CipherStream]]
    @typing.overload
    def __eq__(self, other: CipherStream) -> bool:
        ...
    @typing.overload
    def __eq__(self, other: typing.Any) -> bool:
        ...
    def __getstate__(self) -> int:
        ...
    def __hash__(self) -> int:
        ...
    def __index__(self) -> int:
        ...
    def __init__(self, value: typing.SupportsInt | typing.SupportsIndex) -> None:
        ...
    def __int__(self) -> int:
        ...
    @typing.overload
    def __ne__(self, other: CipherStream) -> bool:
        ...
    @typing.overload
    def __ne__(self, other: typing.Any) -> bool:
        ...
    def __repr__(self) -> str:
        ...
    def __setstate__(self, state: typing.SupportsInt | typing.SupportsIndex) -> None:
        ...
    def __str__(self) -> str:
        ...
    @property
    def name(self) -> str:
        ...
    @property
    def value(self) -> int:
        ...
class CipherInfo:
    """
    The cipher entry serving a layer, as get_cipher reads it
    """
    @property
    def codebook(self) -> bytes:
        """
        The entries one after another, copied; empty for none
        """
    @property
    def codebook_dtype(self) -> CodebookDtype:
        """
        Each value's type
        """
    @property
    def codebook_entries(self) -> int:
        """
        The codebook's entries, entry 0 included
        """
    @property
    def codebook_multiplier(self) -> float:
        """
        A value times this is a correction in 8-bit units
        """
    @property
    def codebook_role(self) -> CodebookRole:
        """
        How the codebook's entries are applied
        """
    @property
    def codebook_values(self) -> int:
        """
        The values in each entry
        """
    @property
    def layer_count(self) -> int:
        """
        The layers it serves; 0 when no entry serves the layer
        """
    @property
    def layer_start(self) -> int:
        """
        The first layer the entry serves, 0 the lowest resolution
        """
    @property
    def model(self) -> bytes:
        """
        The serialized ONNX ModelProto, copied; empty for none
        """
    @property
    def model_contract(self) -> ModelContract:
        """
        The contract the model's tensors follow
        """
    @property
    def model_refusal(self) -> str:
        """
        Why ONNX Runtime refused the layer's model, so read_tile returns its tiles as decoded; empty when it was loaded or there is none
        """
    @property
    def tile_streams(self) -> CipherStream:
        """
        What read_tile_indices reads; undefined for none
        """
class TileIndicesInfo:
    """
    What read_tile_indices wrote
    """
    @property
    def cells(self) -> int:
        """
        The indices written: (tile length / 4) squared
        """
    @property
    def stored(self) -> bool:
        """
        False when the tile carries no indices and every one is 0
        """
class ClinicalEncoding:
    """
    Members:
    
      CLINICAL_UNDEFINED
    
      CLINICAL_HL7_V2
    
      CLINICAL_FHIR_JSON
    
      CLINICAL_FASTFHIR
    """
    CLINICAL_FASTFHIR: typing.ClassVar[ClinicalEncoding]
    CLINICAL_FHIR_JSON: typing.ClassVar[ClinicalEncoding]
    CLINICAL_HL7_V2: typing.ClassVar[ClinicalEncoding]
    CLINICAL_UNDEFINED: typing.ClassVar[ClinicalEncoding]
    __members__: typing.ClassVar[dict[str, ClinicalEncoding]]
    @typing.overload
    def __eq__(self, other: ClinicalEncoding) -> bool:
        ...
    @typing.overload
    def __eq__(self, other: typing.Any) -> bool:
        ...
    def __getstate__(self) -> int:
        ...
    def __hash__(self) -> int:
        ...
    def __index__(self) -> int:
        ...
    def __init__(self, value: typing.SupportsInt | typing.SupportsIndex) -> None:
        ...
    def __int__(self) -> int:
        ...
    @typing.overload
    def __ne__(self, other: ClinicalEncoding) -> bool:
        ...
    @typing.overload
    def __ne__(self, other: typing.Any) -> bool:
        ...
    def __repr__(self) -> str:
        ...
    def __setstate__(self, state: typing.SupportsInt | typing.SupportsIndex) -> None:
        ...
    def __str__(self) -> str:
        ...
    @property
    def name(self) -> str:
        ...
    @property
    def value(self) -> int:
        ...
class ClinicalStreamInfo:
    """
    The slide's clinical stream, as get_clinical_stream reads it
    """
    @property
    def encoding(self) -> ClinicalEncoding:
        """
        The stream's serialization, as the file declares it; undefined for none
        """
    @property
    def stream(self) -> bytes:
        """
        The stream as the file stores it, copied; empty for none
        """
class CipherAppendInfo:
    """
    Where append_cipher put the cipher
    """
    @property
    def at(self) -> int:
        """
        The CIPHER block's byte offset, the slide's length before
        """
    @property
    def precision(self) -> int:
        """
        The entropy table's probability bits; 0 with no codebook
        """
    @property
    def run_size(self) -> int:
        """
        The run, CIPHER to the stream offsets: FILE_SUMMARY's CIPHER_RUN_SIZE
        """
    @property
    def stored_tiles(self) -> int:
        """
        The tiles whose index streams were written
        """
    @property
    def total(self) -> int:
        """
        The run and the tiles' streams: what the slide grew by
        """
class Context:
    """
    Iris Slide Context helper class used for access to GPU encoding and decoding methods. Use of a context is most beneficial when encoding or decoding multiple files as it can optimize and orchistrate an encoding queue.
    """
class Slide:
    """
    Iris Slide Slide (distinct from Iris Core Slide, loader class) is a light-weight wrapper around a whole slide image file used to access slide information and raw image data
    """
    def async_read_tile(self, layer: typing.SupportsInt | typing.SupportsIndex, tile: typing.SupportsInt | typing.SupportsIndex, callback: collections.abc.Callable, z_plane: typing.SupportsInt | typing.SupportsIndex | None = None, correction: TileCorrection = ...) -> None:
        """
        read_tile with its callback: returns at once, and callback(future) follows the read on a thread pool, future.result() being the pixels and the TileReadInfo, or raising what the read raised
        """
    def get_associated_image_info(self, image_label: str) -> tuple[Iris.iris_core.Result, AssociatedImageInfo]:
        """
        Return image information about an associated image such as label or thumbnail
        """
    def get_cipher(self, layer: typing.SupportsInt | typing.SupportsIndex) -> CipherInfo:
        """
        The cipher entry serving the layer: its model, codebook and tile streams, the bytes copied
        """
    def get_clinical_stream(self) -> ClinicalStreamInfo:
        """
        The slide's clinical stream (the patient, the request and its interpretation) as the file stores it, unparsed, and its encoding (ClinicalStreamInfo); a slide with none gives empty bytes and CLINICAL_UNDEFINED. Raises RuntimeError when the stream cannot be read
        """
    def get_info(self) -> tuple[Iris.iris_core.Result, SlideInfo]:
        ...
    def get_tile(self, layer: typing.SupportsInt | typing.SupportsIndex = 0, tile: typing.SupportsInt | typing.SupportsIndex = 0) -> tuple[bytes, TileGetInfo]:
        """
        The tile's stream as the file stores it, still encoded, as bytes (a copy), and what get_tile says of it (TileGetInfo); a Z-stacked tile's focal planes are all in its one stream. A tile that is not encoded gives empty bytes and z_planes 0. Raises RuntimeError when the tile cannot be got.
        """
    def get_tile_read_info(self, layer: typing.SupportsInt | typing.SupportsIndex = 0, tile: typing.SupportsInt | typing.SupportsIndex = 0, z_plane: typing.SupportsInt | typing.SupportsIndex | None = None, correction: TileCorrection = ...) -> TileReadInfo:
        """
        What read_tile would write, with nothing decoded
        """
    def read_associated_image(self, image_label: str) -> numpy.typing.NDArray[numpy.uint8]:
        """
        Return a pixel array containing an associated image such as a label or thubnail in R8G8B8A8 format [width,height,4] numpy array
        """
    @typing.overload
    def read_slide_tile(self, layer_index: typing.SupportsInt | typing.SupportsIndex = 0, tile_index: typing.SupportsInt | typing.SupportsIndex = 0) -> numpy.typing.NDArray[numpy.uint8]:
        ...
    @typing.overload
    def read_slide_tile(self, layer_index: typing.SupportsInt | typing.SupportsIndex = 0, x_tile_index: typing.SupportsInt | typing.SupportsIndex = 0, y_tile_index: typing.SupportsInt | typing.SupportsIndex = 0) -> numpy.typing.NDArray[numpy.uint8]:
        ...
    def read_slide_tile_channels(self, layer_index: typing.SupportsInt | typing.SupportsIndex = 0, tile_index: typing.SupportsInt | typing.SupportsIndex = 0) -> numpy.typing.NDArray[numpy.uint8]:
        """
        The tile's red, green and blue as a [3, length, length] numpy array, length the slide's tile length
        """
    @typing.overload
    def read_tile(self, layer: typing.SupportsInt | typing.SupportsIndex = 0, tile: typing.SupportsInt | typing.SupportsIndex = 0, z_plane: typing.SupportsInt | typing.SupportsIndex | None = None, correction: TileCorrection = ..., *, callback: collections.abc.Callable) -> None:
        """
        read_tile given a callback: the read runs on a thread pool and this returns at once; callback(future) follows it, future.result() being the pixels and the TileReadInfo, or raising what the read raised
        """
    @typing.overload
    def read_tile(self, layer: typing.SupportsInt | typing.SupportsIndex = 0, tile: typing.SupportsInt | typing.SupportsIndex = 0, z_plane: typing.SupportsInt | typing.SupportsIndex | None = None, correction: TileCorrection = ...) -> tuple[numpy.typing.NDArray[numpy.uint8], TileReadInfo]:
        """
        Decode one tile: its [length, length, 4] RGBA array and what the read wrote (TileReadInfo). On a slide opened with open_remote_slide it waits for the tile to be fetched. z_plane names the focal plane, the AV1 stream's shown frame from 0 (Iris-Slide's encoder writes them in Z order); left out, the plane Iris-Slide shows. correction CIPHER, the default, returns the tile corrected by the slide's model and codebook where the slide carries them and this build has ONNX Runtime, DECODED the tile as decoded; TileReadInfo.correction says which it returned. A tile that is not encoded gives an empty array and z_planes 0. Raises RuntimeError when the tile cannot be read.
        """
    def read_tile_indices(self, layer: typing.SupportsInt | typing.SupportsIndex, tile: typing.SupportsInt | typing.SupportsIndex) -> tuple[numpy.typing.NDArray[numpy.uint16], TileIndicesInfo]:
        """
        The tile's VQ indices as a [length / 4, length / 4] uint16 array, and whether the tile stores them
        """
def append_cipher(slide: str, layer_start: typing.SupportsInt | typing.SupportsIndex, layer_count: typing.SupportsInt | typing.SupportsIndex, model: bytes, model_contract: ModelContract, codebook_role: CodebookRole = ..., codebook_entries: typing.SupportsInt | typing.SupportsIndex = 0, codebook_values: typing.SupportsInt | typing.SupportsIndex = 0, codebook_dtype: CodebookDtype = ..., codebook_multiplier: typing.SupportsFloat | typing.SupportsIndex = 0.0, codebook: bytes = b'', tile_indices: collections.abc.Sequence[typing.Annotated[numpy.typing.ArrayLike, numpy.uint16]] = [], lanes: typing.SupportsInt | typing.SupportsIndex = 4) -> CipherAppendInfo:
    """
    Append a cipher to the slide at slide, in place: the ONNX model serving layer_count layers from layer_start (layer 0 the lowest resolution), and, with a codebook role, the codebook (codebook_entries entries of codebook_values values of codebook_dtype, as bytes, entry 0 all zero) and each tile of those layers' indices, one uint16 array a tile in tile offsets order, (tile length / 4) squared of them, an empty array omitting the tile's stream; coded in lanes rANS lanes. Copy the slide first to keep it unchanged. Returns where the cipher went (CipherAppendInfo); raises RuntimeError naming what it refuses, the slide left as it was
    """
def drain_on_received_callbacks(slide: Slide, on_tiles_received: collections.abc.Callable) -> None:
    """
    Calls on_tiles_received on this thread, once, with a list of (layer, tile) for every tile of the slide that arrived since the last drain, in the order they arrived, and not at all when none has. Kept only for a slide opened with keep_retrieved_tile_indices
    """
def fetch_tiles(slide: Slide, network_fn: collections.abc.Callable) -> bool:
    """
    Hands network_fn the slide's next request for the tiles its reads found missing, one run of wanted tiles, and returns whether network_fn was called: call it until it returns False to have every run in flight at once. A failed request's tiles come first. False for a slide opened from a file. An exception network_fn raises is raised here, the request asked for again
    """
def get_codec_version() -> Iris.iris_core.Version:
    """
    Get version of the Iris Slide module specifically, which is distinct from the overall Iris version (Iris.Core.get_version())
    """
def open_remote_slide(source: str, codec_context: Context = None, request_least: typing.SupportsInt | typing.SupportsIndex | None = None, request_most: typing.SupportsInt | typing.SupportsIndex | None = None, capacity: typing.SupportsInt | typing.SupportsIndex = 0, keep_retrieved_tile_indices: bool = False, network_fn: collections.abc.Callable | None = None) -> Slide:
    """
    Open the remote slide at source without downloading it: its header and the blocks the header names are fetched now, two range requests (three for a slide written without IFE's file summary), and each tile the first time it is read, in requests sized from the link the requests measure, or of request_least to request_most bytes when both are given, keeping at most capacity bytes of tiles (0: as many as the file holds). With no network_fn, source is an HTTP or HTTPS URL that serves byte ranges (an object store's, say; another scheme raises ValueError), read through Iris.remote, and the Slide's reads wait for their tiles. The file's size comes from its header, in the first request, so nothing is asked of the host before. With a network_fn(request) of your own, which reads request.size bytes of request.source from request.offset into request.destination and calls request.complete(), now or later on any thread, reads of a tile not yet arrived return resident False, and fetch_tiles hands the requests for the tiles they queued to network_fn. keep_retrieved_tile_indices keeps each tile that arrives for drain_on_received_callbacks. Raises RuntimeError naming the source when the host does not serve ranges or the file is refused
    """
def open_slide(file_path: str, codec_context: Context = None, write_access: bool = False) -> Slide:
    """
    Method to open a whole slide image file at the given file path with optional Iris Slide Context for efficiency and GPU optimizations as well as a write_access boolean flag request mutable access. Returns a NULL object on failure. For more information about failure, use validate_slide_path and examine the result.message
    """
def validate_slide_path(file_path: str) -> Iris.iris_core.Result:
    """
    Method to validate a whole slide image file to assess if the file path can produce a valid Iris Slide Slide. Returns a Result with possible erorr message on failure
    """
def want_tiles(slide: Slide, wanted: collections.abc.Sequence[tuple[typing.SupportsInt | typing.SupportsIndex, typing.SupportsInt | typing.SupportsIndex]], on_released: collections.abc.Callable) -> None:
    """
    Says which tiles of the slide are still wanted, the tiles in view, as a list of (layer, tile): each not yet arrived nor in flight is wanted and queued, and a queued tile neither in the latest list nor read since is let go when fetch_tiles reaches it, and no request carries it. Calls on_released on this thread, once, with a list of (layer, tile) for every tile let go since the last call, and not at all when none was, so a caller awaiting them reads them again when they come back into view. Nothing for a slide opened from a file. Raises RuntimeError naming a layer or tile the slide does not have, nothing changed
    """
