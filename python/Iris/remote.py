# Copyright (c) 2026 Aptix Bio
#
# RTM Phantom_04, Phantom_06
"""The network function Iris.Slide reads a remote slide through: HTTP range requests with the standard
library's http.client, so the module needs no network package (ARCHITECTURE D13, decided 2026-12-07:
each binding brings its own network function, and the C++ library none). Each thread keeps one connection
to each host it reads, since a request on a new connection pays the TCP and TLS handshakes first:
two of the three round trips a request to the hosted test slides took (measured 2026-12-07). It
follows no redirect and no proxy setting, which urllib would.

Slide.open_remote_slide uses fetch for every range the slide asks for, the file's size taken from its
header: the header and summary, the span of blocks they name, and requests for tiles. submit
runs a read given a callback on this module's thread pool. A caller with a network function of its
own passes it to open_remote_slide as network_fn and fetches with Slide.fetch_tiles.
"""
from __future__ import annotations

import contextlib
import http.client
import re
import threading
import urllib.parse
from collections.abc import Callable, Iterator
from concurrent.futures import Future, ThreadPoolExecutor
from typing import Protocol, TypeVar

_PARTIAL_CONTENT = 206
_TIMEOUT_SECONDS = 60.0
# RTM Phantom_09
# How many more bytes of a reply arrive before the slide is told of them: readinto1 returns what the
# socket holds, as little as one TLS record (1,369 bytes from the hosted store, 2026-12-08), so a call
# for each would cross into the library about 80 times a MiB; at 64 KiB a call makes about eight tiles readable.
_RECEIVED_STEP = 64 * 1024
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


# RTM Phantom_11
def _shown(url: str) -> str:
    """url as every message names it: up to its first ? or #, and without its user:password@, since a URL's
    query or fragment may carry a signed URL's token or a case identifier and its userinfo a credential, and a
    caller shows these messages."""
    kept = re.split(r"[?#]", url, maxsplit=1)[0]
    return re.sub(r"^([A-Za-z][A-Za-z0-9+.-]*://)[^/]*@", r"\1", kept)   # to the authority's last @, as C++'s shown_source


@contextlib.contextmanager
def _reply(url: str, method: str, headers: dict[str, str]) -> Iterator[http.client.HTTPResponse]:
    """The host's reply to method on url, over this thread's connection to its host, a new one when
    the thread has none. The connection is kept once its reply has been read through without an
    error, and closed on any error, since a reply cut short leaves it mid-stream. A kept connection
    the host closed while it sat idle fails at the request's first send or before its reply's first
    byte; it is replaced once by a new connection, since a range GET changes nothing on the
    host, so sending one again is safe."""
    parts = urllib.parse.urlsplit(url)
    connection_type = _CONNECTION_TYPES.get(parts.scheme)
    if connection_type is None:
        raise ValueError(f"{_shown(url)} is not an HTTP or HTTPS URL, which this network function reads")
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
        # RTM Phantom_11: http.client's own message quotes the whole URL, query included, so it is replaced, and
        # its cause dropped, which carries the same text.
        except http.client.InvalidURL:
            raise ValueError(f"{_shown(url)} holds a space or control character, which a request line cannot carry") from None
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
    def on_received(self, received: int) -> None: ...


def serves(source: str) -> bool:
    """Whether fetch reads source: an HTTP or HTTPS URL. A remote Slide whose source it serves waits
    for its tiles when read; any other is its caller's to fetch for."""
    return source.startswith(("http://", "https://"))


class _Reply(Protocol):
    """What _received_into reads a reply's body through: http.client.HTTPResponse's readinto1."""

    def readinto1(self, buffer: memoryview, /) -> int: ...


def _received_into(reply: _Reply, destination: memoryview, on_received: Callable[[int], object] | None) -> int:
    """Reads reply's body into destination in the pieces the socket gives (readinto1, at most one read
    of it; readinto would fill the whole buffer first), calling on_received with the bytes written so
    far once _RECEIVED_STEP more have arrived, and at the end. A read cut short still tells on_received
    of what arrived before it, so the tiles in them are readable. Returns the bytes written."""
    written = 0
    reported = 0
    try:
        while written < len(destination):
            read = reply.readinto1(destination[written:])
            if not read:
                break
            written += read
            if on_received is not None and written - reported >= _RECEIVED_STEP:
                on_received(written)
                reported = written
    except (OSError, http.client.HTTPException):   # the connection cut: what came before it still lands
        if on_received is not None and written > reported:
            on_received(written)
        raise
    if on_received is not None and written > reported:
        on_received(written)
    return written


def fetch_range(url: str, offset: int, size: int, destination: memoryview,
                on_received: Callable[[int], object] | None = None) -> None:
    """Reads size bytes of the file at url from byte offset into destination, by one range request,
    calling on_received(bytes written so far) as the reply arrives when it is given (a remote
    slide's FetchRequest.on_received), so the tiles in the bytes that came are readable before the rest.

    A host that answers with the whole file (status 200) is refused naming the URL, since a slide is
    read by ranges; so is a reply of another length.
    """
    with _reply(url, "GET", {"Range": f"bytes={offset}-{offset + size - 1}"}) as reply:
        if reply.status != _PARTIAL_CONTENT:
            raise RuntimeError(
                f"{_shown(url)} answered a range request for bytes {offset}-{offset + size - 1} with status {reply.status}, "
                f"where a partial reply ({_PARTIAL_CONTENT}) was asked for: the host does not serve byte ranges")
        written = _received_into(reply, destination[:size], on_received)
        if written != size:
            raise RuntimeError(f"{_shown(url)} answered the range {offset}-{offset + size - 1} ({size} bytes) with {written} bytes")
        if reply.read(1):
            raise RuntimeError(f"{_shown(url)} answered the range {offset}-{offset + size - 1} ({size} bytes) with more bytes than it holds")


def fetch(request: Request) -> None:
    """The network function: request's range of its source, into its destination, each tile readable as
    its bytes arrive, then its completion. A failed read completes the request with the failure, which
    raises it; the slide asks again for the tiles that had not arrived."""
    try:
        fetch_range(request.source, request.offset, request.size, request.destination, request.on_received)
    except (OSError, http.client.HTTPException, RuntimeError) as error:   # socket and TLS errors are OSErrors
        request.complete(f"{type(error).__name__}: {error}")
    else:
        request.complete()


def submit(read: Callable[[], _T], callback: Callable[[Future[_T]], object]) -> None:
    """Runs read on this module's thread pool and calls callback with its future once it is done:
    future.result() is what read returned, or raises what it raised."""
    _READS.submit(read).add_done_callback(callback)
