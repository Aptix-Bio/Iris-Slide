from __future__ import annotations
import numpy
import numpy.typing
import typing
import typing_extensions
from . import Slide
__all__: list[str] = ['Buffer', 'BufferStrength', 'Domain', 'Extent', 'Format', 'LayerExtent', 'Result', 'Severity', 'Slide', 'Version']
class Version:
    """
    Iris version (major, minor, and build number)
    """
    def __repr__(self) -> str:
        ...
    @property
    def build(self) -> int:
        ...
    @property
    def major(self) -> int:
        ...
    @property
    def minor(self) -> int:
        ...
class Severity:
    """
    Members:
    
      SUCCESS
    
      WARNING
    
      FAILURE
    """
    FAILURE: typing.ClassVar[Severity]
    SUCCESS: typing.ClassVar[Severity]
    WARNING: typing.ClassVar[Severity]
    __members__: typing.ClassVar[dict[str, Severity]]
    @typing.overload
    def __eq__(self, other: Severity) -> bool:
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
    def __ne__(self, other: Severity) -> bool:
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
class Domain:
    """
    Members:
    
      IRIS_HEADERS
    
      IRIS_FILE_EXTENSION
    
      IRIS_SLIDE
    
      IRIS_CORE
    """
    IRIS_CORE: typing.ClassVar[Domain]
    IRIS_FILE_EXTENSION: typing.ClassVar[Domain]
    IRIS_HEADERS: typing.ClassVar[Domain]
    IRIS_SLIDE: typing.ClassVar[Domain]
    __members__: typing.ClassVar[dict[str, Domain]]
    @typing.overload
    def __eq__(self, other: Domain) -> bool:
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
    def __ne__(self, other: Domain) -> bool:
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
class Result:
    def __repr__(self) -> str:
        ...
    def failed(self) -> bool:
        """
        True only for a failure
        """
    def is_warning(self) -> bool:
        ...
    def succeeded(self) -> bool:
        """
        True for success and for a warning
        """
    @property
    def code(self) -> int:
        """
        The domain's own error code (for the codec, IrisSlide::SlideError)
        """
    @property
    def domain(self) -> Domain:
        ...
    @property
    def message(self) -> str:
        ...
    @property
    def severity(self) -> Severity:
        ...
class Format:
    """
    Members:
    
      FORMAT_B8G8R8
    
      FORMAT_R8G8B8
    
      FORMAT_B8G8R8A8
    
      FORMAT_R8G8B8A8
    """
    FORMAT_B8G8R8: typing.ClassVar[Format]
    FORMAT_B8G8R8A8: typing.ClassVar[Format]
    FORMAT_R8G8B8: typing.ClassVar[Format]
    FORMAT_R8G8B8A8: typing.ClassVar[Format]
    __members__: typing.ClassVar[dict[str, Format]]
    @typing.overload
    def __eq__(self, other: Format) -> bool:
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
    def __ne__(self, other: Format) -> bool:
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
class LayerExtent:
    def __repr__(self) -> str:
        ...
    @property
    def downsample(self) -> float:
        ...
    @property
    def scale(self) -> float:
        ...
    @property
    def x_tiles(self) -> int:
        ...
    @property
    def y_tiles(self) -> int:
        ...
class Extent:
    def __repr__(self) -> str:
        ...
    @property
    def height(self) -> int:
        ...
    @property
    def layers(self) -> list[LayerExtent]:
        ...
    @property
    def width(self) -> int:
        ...
class BufferStrength:
    """
    Members:
    
      REFERENCE_WEAK
    
      REFERENCE_STRONG
    """
    REFERENCE_STRONG: typing.ClassVar[BufferStrength]
    REFERENCE_WEAK: typing.ClassVar[BufferStrength]
    __members__: typing.ClassVar[dict[str, BufferStrength]]
    @typing.overload
    def __eq__(self, other: BufferStrength) -> bool:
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
    def __ne__(self, other: BufferStrength) -> bool:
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
class Buffer:
    @typing.overload
    def __init__(self: typing_extensions.Buffer, arg0: BufferStrength) -> None:
        ...
    @typing.overload
    def __init__(self: typing_extensions.Buffer, arg0: BufferStrength, arg1: typing.SupportsInt | typing.SupportsIndex) -> None:
        ...
    def data(self: typing_extensions.Buffer) -> numpy.typing.NDArray[numpy.uint8]:
        ...
    def get_strength(self: typing_extensions.Buffer) -> BufferStrength:
        ...
