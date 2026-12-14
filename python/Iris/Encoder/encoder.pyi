from __future__ import annotations
import collections.abc
import typing
__all__: list[str] = ['Encoder', 'EncoderProgress', 'EncoderState', 'create_encoder', 'dispatch_encoder', 'encoder_output_name', 'encoder_progress', 'interrupt_encoder']
class EncoderState:
    """
    Members:
    
      READY
    
      ACTIVE
    
      DONE
    
      FAILED
    
      INTERRUPTED
    """
    ACTIVE: typing.ClassVar[EncoderState]
    DONE: typing.ClassVar[EncoderState]
    FAILED: typing.ClassVar[EncoderState]
    INTERRUPTED: typing.ClassVar[EncoderState]
    READY: typing.ClassVar[EncoderState]
    __members__: typing.ClassVar[dict[str, EncoderState]]
    @typing.overload
    def __eq__(self, other: EncoderState) -> bool:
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
    def __ne__(self, other: EncoderState) -> bool:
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
class EncoderProgress:
    """
    A snapshot of an encode
    """
    @property
    def error(self) -> str:
        ...
    @property
    def file(self) -> str:
        ...
    @property
    def fraction(self) -> float:
        ...
    @property
    def memory_budget(self) -> int:
        ...
    @property
    def peak_resident_bytes(self) -> int:
        ...
    @property
    def resident_bytes(self) -> int:
        ...
    @property
    def state(self) -> EncoderState:
        ...
class Encoder:
    """
    An encoder for one slide; it encodes once
    """
def create_encoder(source: str, destination: str, quality: typing.SupportsInt | typing.SupportsIndex = 80, subsampling: str | None = None, memory_budget: typing.SupportsInt | typing.SupportsIndex = 0, concurrency: typing.SupportsInt | typing.SupportsIndex = ..., layer_step: typing.SupportsInt | typing.SupportsIndex = 2, i2s_attributes: collections.abc.Mapping[str, str] = {}, i2s_version: typing.SupportsInt | typing.SupportsIndex = 0, encoding: str = 'av1', effort: typing.SupportsInt | typing.SupportsIndex = 0, model: str = 'reference', codebook_entries: typing.SupportsInt | typing.SupportsIndex = 16, codebook_lambda: typing.SupportsFloat | typing.SupportsIndex = 10.0, samples: typing.SupportsInt | typing.SupportsIndex = 576, validate: bool = False, precision: str = '', ssim: bool = False, tier: str = 'first', write_order: str = 'row') -> Encoder:
    """
    An encoder for one slide (a DICOM whole-slide instance: JPEG, JPEG 2000 or HTJ2K frames), writing <source stem>.<encoding>.iris into destination, its tiles 'jpeg' or 'av1'; subsampling left as None takes the encoding's default ('422' for jpeg; av1 is '420' alone); effort is how hard to work on each tile, 0 (fastest) to 6 (slowest, usually smallest), av1 only; raises RuntimeError naming what it refuses
    """
def dispatch_encoder(encoder: Encoder) -> None:
    """
    Starts the encode and returns; raises when the encoder was already dispatched
    """
def encoder_output_name(source: str, encoding: str = 'av1') -> str:
    """
    The file name an encode of source writes in encoding ('jpeg' or 'av1')
    """
def encoder_progress(encoder: Encoder) -> EncoderProgress:
    """
    A snapshot of the encode
    """
def interrupt_encoder(encoder: Encoder) -> None:
    """
    Stops an active encode; it leaves no file
    """
