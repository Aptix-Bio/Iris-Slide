# RTM Phantom_04, Phantom_06
"""The transport Iris.Slide reads a remote slide through: HTTP range requests with the standard
library's urllib, so the module needs no network package (ARCHITECTURE D13, decided 2026-12-07:
each binding brings its own transport, and the C++ library none).

Slide.open_remote_slide asks content_length for the file's size, then hands fetch to the slide's
phantom for every range it asks for: the header and summary, the span of blocks they name, and
windows of tiles. submit runs a read given a callback on this module's thread pool. A caller with a
transport of its own drives a phantom directly (Slide.create_phantom, Slide.fetch_missing).
"""
from __future__ import annotations

import urllib.request
from collections.abc import Callable
from concurrent.futures import Future, ThreadPoolExecutor
from typing import Protocol, TypeVar

_PARTIAL_CONTENT = 206
_TIMEOUT_SECONDS = 60.0
# Sent as each request's User-Agent: hosts behind a bot filter refuse urllib's own (the hosted decode
# goldens answer "Python-urllib/3.x" with 403, measured 2026-12-07).
_USER_AGENT = "Iris-Slide"
_T = TypeVar("_T")
_READS = ThreadPoolExecutor(thread_name_prefix="IrisSlideRemote")


class Request(Protocol):
    """What fetch needs of Slide.FetchRequest."""

    @property
    def source(self) -> str: ...
    @property
    def offset(self) -> int: ...
    @property
    def size(self) -> int: ...
    @property
    def destination(self) -> memoryview: ...
    def complete(self, error: str | None = None) -> None: ...


def serves(source: str) -> bool:
    """Whether fetch reads source: an HTTP or HTTPS URL. A Slide whose phantom's source it serves
    waits for its tiles when read; any other phantom is its caller's to drive."""
    return source.startswith(("http://", "https://"))


def content_length(url: str) -> int:
    """The length in bytes of the file at url, from a HEAD request's Content-Length."""
    head = urllib.request.Request(url, headers={"User-Agent": _USER_AGENT}, method="HEAD")
    with urllib.request.urlopen(head, timeout=_TIMEOUT_SECONDS) as reply:
        length = reply.headers.get("Content-Length")
    if length is None or not length.isdigit():
        raise RuntimeError(f"{url} answered HEAD with Content-Length {length!r}, which is not a length in bytes")
    return int(length)


def fetch_range(url: str, offset: int, size: int, destination: memoryview) -> None:
    """Reads size bytes of the file at url from byte offset into destination, by one range request.

    A host that answers with the whole file (status 200) is refused naming the URL, since a slide is
    read by ranges; so is a reply of another length.
    """
    headers = {"Range": f"bytes={offset}-{offset + size - 1}", "User-Agent": _USER_AGENT}
    with urllib.request.urlopen(urllib.request.Request(url, headers=headers), timeout=_TIMEOUT_SECONDS) as reply:
        if reply.status != _PARTIAL_CONTENT:
            raise RuntimeError(
                f"{url} answered a range request for bytes {offset}-{offset + size - 1} with status {reply.status}, "
                f"where a partial reply ({_PARTIAL_CONTENT}) was asked for: the host does not serve byte ranges")
        written = 0
        while written < size:
            read = reply.readinto(destination[written:size])
            if not read:
                break
            written += read
        if written != size:
            raise RuntimeError(f"{url} answered the range {offset}-{offset + size - 1} ({size} bytes) with {written} bytes")
        if reply.read(1):
            raise RuntimeError(f"{url} answered the range {offset}-{offset + size - 1} ({size} bytes) with more bytes than it holds")


def fetch(request: Request) -> None:
    """The transport: request's range of its source, into its destination, then its completion. A
    failed read completes the request with the failure, which raises it; the phantom asks again."""
    try:
        fetch_range(request.source, request.offset, request.size, request.destination)
    except (OSError, RuntimeError) as error:   # urllib's URLError and HTTPError are OSErrors
        request.complete(f"{type(error).__name__}: {error}")
    else:
        request.complete()


def submit(read: Callable[[], _T], callback: Callable[[Future[_T]], object]) -> None:
    """Runs read on this module's thread pool and calls callback with its future once it is done:
    future.result() is what read returned, or raises what it raised."""
    _READS.submit(read).add_done_callback(callback)
