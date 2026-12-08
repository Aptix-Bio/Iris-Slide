# RTM Phantom_04, Phantom_06
"""The transport Iris.Slide reads a remote slide through: HTTP range requests with the standard
library's http.client, so the module needs no network package (ARCHITECTURE D13, decided 2026-12-07:
each binding brings its own transport, and the C++ library none). Each thread keeps one connection
to each host it reads, since a request on a new connection pays the TCP and TLS handshakes first:
two of the three round trips a request to the hosted test slides took (measured 2026-12-07). It
follows no redirect and no proxy setting, which urllib would.

Slide.open_remote_slide asks content_length for the file's size, then hands fetch to the slide's
phantom for every range it asks for: the header and summary, the span of blocks they name, and
requests for tiles. submit runs a read given a callback on this module's thread pool. A caller with a
transport of its own drives a phantom directly (Slide.create_phantom, Slide.fetch_missing).
"""
from __future__ import annotations

import contextlib
import http.client
import threading
import urllib.parse
from collections.abc import Callable, Iterator
from concurrent.futures import Future, ThreadPoolExecutor
from typing import Protocol, TypeVar

_PARTIAL_CONTENT = 206
_TIMEOUT_SECONDS = 60.0
# Sent as each request's User-Agent: hosts behind a bot filter refuse a library's own (the hosted
# decode goldens answer urllib's "Python-urllib/3.x" with 403, measured 2026-12-07).
_USER_AGENT = "Iris-Slide"
_CONNECTION_TYPES: dict[str, type[http.client.HTTPConnection]] = {
    "http": http.client.HTTPConnection, "https": http.client.HTTPSConnection}
_T = TypeVar("_T")
_READS = ThreadPoolExecutor(thread_name_prefix="IrisSlideRemote")


class _Connections(threading.local):
    """This thread's open connections, one per scheme and host, each kept for the thread's next
    request to that host. They live as long as their thread; the pool's threads live as long as
    the process, which closes their sockets as it ends."""

    def __init__(self) -> None:
        self.open: dict[tuple[str, str], http.client.HTTPConnection] = {}


_CONNECTIONS = _Connections()


def _sent(connection: http.client.HTTPConnection, method: str, target: str, headers: dict[str, str]) -> http.client.HTTPResponse:
    connection.request(method, target, headers=headers)
    return connection.getresponse()


@contextlib.contextmanager
def _reply(url: str, method: str, headers: dict[str, str]) -> Iterator[http.client.HTTPResponse]:
    """The host's reply to method on url, over this thread's connection to its host, a new one when
    the thread has none. The connection is kept once its reply has been read through without an
    error, and closed on any error, since a reply cut short leaves it mid-stream. A kept connection
    the host closed while it sat idle fails at the request's first send or before its reply's first
    byte; it is replaced once by a new connection, since a HEAD and a range GET change nothing on the
    host, so sending one again is safe."""
    parts = urllib.parse.urlsplit(url)
    connection_type = _CONNECTION_TYPES.get(parts.scheme)
    if connection_type is None:
        raise ValueError(f"{url} is not an HTTP or HTTPS URL, which this transport reads")
    origin = (parts.scheme, parts.netloc)
    target = (parts.path or "/") + (f"?{parts.query}" if parts.query else "")
    sent = {"User-Agent": _USER_AGENT, **headers}
    connection = _CONNECTIONS.open.pop(origin, None)
    reused = connection is not None
    if connection is None:
        connection = connection_type(parts.netloc, timeout=_TIMEOUT_SECONDS)
    kept = False
    try:
        try:
            reply = _sent(connection, method, target, sent)
        # How a host's close reaches a kept connection: http.client's RemoteDisconnected (a
        # ConnectionResetError) or a reset on POSIX, an abort on Windows, a broken pipe on the send.
        except (ConnectionResetError, ConnectionAbortedError, BrokenPipeError):
            if not reused:
                raise
            connection.close()
            connection = connection_type(parts.netloc, timeout=_TIMEOUT_SECONDS)
            reply = _sent(connection, method, target, sent)
        with reply:
            yield reply
        kept = True
    finally:
        if kept:
            _CONNECTIONS.open[origin] = connection
        else:
            connection.close()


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
    with _reply(url, "HEAD", {}) as reply:
        length = reply.headers.get("Content-Length")
    if length is None or not length.isdigit():
        raise RuntimeError(f"{url} answered HEAD with Content-Length {length!r}, which is not a length in bytes")
    return int(length)


def fetch_range(url: str, offset: int, size: int, destination: memoryview) -> None:
    """Reads size bytes of the file at url from byte offset into destination, by one range request.

    A host that answers with the whole file (status 200) is refused naming the URL, since a slide is
    read by ranges; so is a reply of another length.
    """
    with _reply(url, "GET", {"Range": f"bytes={offset}-{offset + size - 1}"}) as reply:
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
    except (OSError, http.client.HTTPException, RuntimeError) as error:   # socket and TLS errors are OSErrors
        request.complete(f"{type(error).__name__}: {error}")
    else:
        request.complete()


def submit(read: Callable[[], _T], callback: Callable[[Future[_T]], object]) -> None:
    """Runs read on this module's thread pool and calls callback with its future once it is done:
    future.result() is what read returned, or raises what it raised."""
    _READS.submit(read).add_done_callback(callback)
