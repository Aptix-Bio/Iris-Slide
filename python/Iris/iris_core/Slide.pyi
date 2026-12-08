"""
This is the Slide submodule that allows access to Iris Encoded Slide Files
"""
import Iris.iris_core
from __future__ import annotations
import collections.abc
import numpy
import numpy.typing
import typing
__all__: list[str] = ['AssociatedImageEncoding', 'AssociatedImageInfo', 'Attributes', 'CipherAppendInfo', 'CipherInfo', 'CipherStream', 'ClinicalEncoding', 'ClinicalStreamInfo', 'CodebookDtype', 'CodebookRole', 'Context', 'Encoding', 'FetchRequest', 'Metadata', 'MetadataType', 'ModelContract', 'Phantom', 'RequestsInFlight', 'Slide', 'SlideInfo', 'TileCorrection', 'TileGetInfo', 'TileIndicesInfo', 'TileReadInfo', 'append_cipher', 'create_phantom', 'fetch_missing', 'get_codec_version', 'get_phantom_slide', 'get_slide_phantom', 'open_remote_slide', 'open_slide', 'validate_slide_path']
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
        False for a remote slide's tile its phantom does not hold yet; the reads of Slide wait for it, so only a phantom driven by the caller returns it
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
class RequestsInFlight:
    """
    How many requests for tiles a phantom's transport carries at once: ONE plans each to take every wanted tile within its most and pad to its least; MANY plans each as one run of wanted tiles, padded only for a lone read
    
    Members:
    
      ONE
    
      MANY
    """
    MANY: typing.ClassVar[RequestsInFlight]
    ONE: typing.ClassVar[RequestsInFlight]
    __members__: typing.ClassVar[dict[str, RequestsInFlight]]
    @typing.overload
    def __eq__(self, other: RequestsInFlight) -> bool:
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
    def __ne__(self, other: RequestsInFlight) -> bool:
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
class Phantom:
    """
    A remote slide's phantom: its arena, its tile table and the requests in flight (create_phantom). open_remote_slide makes and drives one itself
    """
class FetchRequest:
    """
    One range a phantom asks the caller's transport for, and its completion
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
        Lands the request, once: with no error after destination is written, with the transport's error otherwise. Raises RuntimeError with what landing refused, the error itself included; a request dropped uncompleted is asked for again
        """
    @property
    def destination(self) -> memoryview:
        """
        Where they go: a writable memoryview of exactly size bytes in the phantom's arena, which keeps the request and the phantom alive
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
        The remote file as create_phantom named it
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
def create_phantom(source: str, file_size: typing.SupportsInt | typing.SupportsIndex, request_least: typing.SupportsInt | typing.SupportsIndex | None = None, request_most: typing.SupportsInt | typing.SupportsIndex | None = None, capacity: typing.SupportsInt | typing.SupportsIndex = 0, in_flight: RequestsInFlight = ..., codec_context: Context = None) -> Phantom:
    """
    A phantom of the remote file source (a URL or key the transport knows) of file_size bytes, nothing read yet, its requests sized from the link they measure, or of request_least to request_most bytes when both are given, planned for a transport carrying in_flight requests at once (ONE, the default, or MANY): drive it with fetch_missing and a transport of your own, and get its Slide with get_phantom_slide. open_remote_slide does this with the module's HTTP transport
    """
def fetch_missing(phantom: Phantom, fetch: collections.abc.Callable) -> bool:
    """
    Takes the phantom's next request, the header and summary first, then the blocks they name, then requests for the tiles reads found missing, and calls fetch(request) with it; returns whether fetch was called. fetch reads request.size bytes of request.source from request.offset into request.destination, then calls request.complete(), now or later on any thread. An exception fetch raises is raised here, the request asked for again
    """
def get_codec_version() -> Iris.iris_core.Version:
    """
    Get version of the Iris Slide module specifically, which is distinct from the overall Iris version (Iris.Core.get_version())
    """
def get_phantom_slide(phantom: Phantom) -> Slide | None:
    """
    The phantom's Slide once its structure has landed, None before. Its reads of a tile not yet landed return resident False and queue the tile for fetch_missing. Raises RuntimeError with the phantom's refusal
    """
def get_slide_phantom(slide: Slide) -> Phantom | None:
    """
    The phantom behind a remote slide, None for a slide opened from a file
    """
def open_remote_slide(url: str, codec_context: Context = None, request_least: typing.SupportsInt | typing.SupportsIndex | None = None, request_most: typing.SupportsInt | typing.SupportsIndex | None = None, capacity: typing.SupportsInt | typing.SupportsIndex = 0, in_flight: RequestsInFlight = ...) -> Slide:
    """
    Open the slide at an HTTP or HTTPS URL that serves byte ranges (an object store's, say; another scheme raises ValueError), read through a phantom this call makes: its header and the blocks the header names are fetched now, two range requests (three for a slide written without IFE's file summary), and each tile the first time it is read, in requests sized from the link the requests measure, or of request_least to request_most bytes when both are given, keeping at most capacity bytes of tiles (0: as many as the file holds). in_flight, MANY by default, says the module's transport carries many requests at once (reads given a callback fetch on its thread pool together), so each request is one run of wanted tiles and a read alone is padded as before. The Slide reads as a local one; its reads wait for their tiles. Raises RuntimeError naming the URL when the host does not serve ranges or the file is refused
    """
def open_slide(file_path: str, codec_context: Context = None, write_access: bool = False) -> Slide:
    """
    Method to open a whole slide image file at the given file path with optional Iris Slide Context for efficiency and GPU optimizations as well as a write_access boolean flag request mutable access. Returns a NULL object on failure. For more information about failure, use validate_slide_path and examine the result.message
    """
def validate_slide_path(file_path: str) -> Iris.iris_core.Result:
    """
    Method to validate a whole slide image file to assess if the file path can produce a valid Iris Slide Slide. Returns a Result with possible erorr message on failure
    """
