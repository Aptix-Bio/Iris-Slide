# Copyright (c) 2026 Aptix Bio
#
# RTM Phantom_01, Phantom_04, Phantom_06, Phantom_09
"""A remote slide read over HTTP (PhantomSlide_20, ARCHITECTURE D13), against the installed module:
open_remote_slide and its reads, which wait for their tiles; read_tile given a callback; a slide given
the caller's own network function; the module network function's one connection per thread and host, and its replacing one the host closed while idle; a reply cut mid-stream, whose
tiles that came land and whose retry asks only for the rest; and a host that does not serve byte
ranges.

The slides are the hosted decode goldens, read over HTTP from IRIS_SLIDE_REMOTE and compared with the
copies the Python build's python_goldens_fetch test puts in IRIS_SLIDE_GOLDENS. The build sets both,
the address the one its pins name (tests/decode_goldens.cmake), so the two are always one set.
"""
import http.server
import os
import re
import socket
import threading
import unittest
from concurrent.futures import Future
from pathlib import Path
from types import TracebackType

import numpy
import numpy.typing

from Iris import Slide, remote

JPEG = "iris/grid_8x8.jpeg.iris"
STACK = "iris/grid_8x8_z5.av1.iris"
TOP_LAYER = 3          # an 8 x 8-tile golden at layer step 2 has four layers
TILES = 64
OPENING_REQUESTS = 2   # the header and summary, then the blocks they name
# The refusal of one request size bound alone, up to the bound it names.
REFUSAL = "a fixed request size takes both request_least and request_most, and a request size taken from the link neither; "
PATIENCE_SECONDS = 60.0
TileRead = tuple[numpy.typing.NDArray[numpy.uint8], Slide.TileReadInfo]


def remote_url(name: str) -> str:
    address = os.environ.get("IRIS_SLIDE_REMOTE")
    if not address:
        raise RuntimeError("IRIS_SLIDE_REMOTE is unset; the Python build's python_encoder test sets it")
    return f"{address}/{name}"


def goldens() -> Path:
    folder = os.environ.get("IRIS_SLIDE_GOLDENS")
    if not folder:
        raise RuntimeError("IRIS_SLIDE_GOLDENS is unset; the Python build's python_goldens_fetch test sets it")
    return Path(folder)


class RangeHost:
    """A local HTTP/1.1 host serving one file's byte ranges at url, counting the TCP connections it
    accepts and the requests it answers, and keeping each range asked for (first and last byte). With
    close_when_idle it closes each connection after its reply without saying so, as a host does once a
    connection's idle timeout passes. With cut_get it sends only the first half of that GET's reply (the
    first GET is 1) and then closes the connection, as a link that drops mid-reply does; cut_bytes is
    the half it sent."""

    def __init__(self, body: bytes, *, close_when_idle: bool = False, cut_get: int | None = None) -> None:
        self.connections = 0
        self.requests = 0
        self.ranges: list[tuple[int, int]] = []
        self.cut_bytes = 0
        counted = threading.Lock()   # the server answers each connection on its own thread
        host = self

        class Ranges(http.server.BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"   # persistent connections unless a reply says otherwise

            def setup(self) -> None:
                super().setup()
                with counted:
                    host.connections += 1

            def do_HEAD(self) -> None:
                with counted:
                    host.requests += 1
                self.send_response(200)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.close_connection = close_when_idle

            def do_GET(self) -> None:
                with counted:
                    host.requests += 1
                asked = re.fullmatch(r"bytes=(\d+)-(\d+)", self.headers.get("Range", ""))
                if asked is None:
                    raise AssertionError(f"a request without a byte range: {self.headers.get('Range')!r}")
                first, last = int(asked[1]), int(asked[2])
                with counted:
                    host.ranges.append((first, last))
                    cut = len(host.ranges) == cut_get
                    if cut:
                        host.cut_bytes = (last + 1 - first) // 2
                self.send_response(206)
                self.send_header("Content-Range", f"bytes {first}-{last}/{len(body)}")
                self.send_header("Content-Length", str(last + 1 - first))
                self.end_headers()
                if not cut:
                    self.wfile.write(body[first:last + 1])
                    self.close_connection = close_when_idle
                    return
                self.wfile.write(body[first:first + host.cut_bytes])   # half the reply, then the link drops
                self.wfile.flush()
                self.connection.shutdown(socket.SHUT_WR)
                self.close_connection = True

            def log_message(self, format: str, *args: object) -> None:   # the test's output stays its own
                pass

        self._server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Ranges)
        self.url = f"http://127.0.0.1:{self._server.server_address[1]}/{JPEG}"

    def __enter__(self) -> "RangeHost":
        threading.Thread(target=self._server.serve_forever, daemon=True).start()
        return self

    def __exit__(self, kind: type[BaseException] | None, error: BaseException | None, trace: TracebackType | None) -> None:
        self._server.shutdown()
        self._server.server_close()


class Pieces:
    """A reply's body that arrives in the given pieces, one a readinto1, as a socket gives them; with
    reset_after, the connection resets once that many pieces have come."""

    def __init__(self, pieces: list[bytes], *, reset_after: int | None = None) -> None:
        self._pieces = list(pieces)
        self._reset_after = reset_after
        self._given = 0

    def readinto1(self, buffer: memoryview, /) -> int:
        if self._given == self._reset_after:
            raise ConnectionResetError("the test's link reset mid-reply")
        if not self._pieces:
            return 0
        piece = self._pieces.pop(0)
        buffer[:len(piece)] = piece
        self._given += 1
        return len(piece)


# RTM Phantom_09
class ReceivedPiecesTest(unittest.TestCase):
    """The module network function tells the slide of a reply's bytes as they arrive: every 64 KiB or more,
    at the end, and before a reset is raised."""

    STEP = 64 * 1024

    def test_bytes_are_said_received_every_step_and_at_the_end(self) -> None:
        pieces = [bytes([n]) * (self.STEP // 2) for n in range(5)] + [b"end"]   # two and a half steps, then 3 bytes
        destination = memoryview(bytearray(sum(map(len, pieces))))
        said: list[int] = []
        written = remote._received_into(Pieces(pieces), destination, said.append)
        self.assertEqual(written, len(destination))
        self.assertEqual(bytes(destination), b"".join(pieces))
        # Once a step had come, again at the second, and at the end with the half step and 3 bytes after it.
        self.assertEqual(said, [self.STEP, 2 * self.STEP, len(destination)])

    def test_bytes_that_came_before_a_reset_are_said_received_then_the_reset_raised(self) -> None:
        pieces = [b"a" * 1000, b"b" * 1000, b"c" * 1000]
        said: list[int] = []
        with self.assertRaises(ConnectionResetError):
            remote._received_into(Pieces(pieces, reset_after=2), memoryview(bytearray(3000)), said.append)
        self.assertEqual(said, [2000])

    def test_a_reply_read_with_nothing_to_tell_says_nothing(self) -> None:
        destination = memoryview(bytearray(10))
        self.assertEqual(remote._received_into(Pieces([b"0123456789"]), destination, None), 10)

    def test_a_count_said_received_that_falls_is_refused_naming_both(self) -> None:
        golden = (goldens() / JPEG).read_bytes()
        checked: list[int] = []

        def network_fn(request: Slide.FetchRequest) -> None:
            request.destination[:] = golden[request.offset:request.offset + request.size]
            request.on_received(request.size)
            with self.assertRaisesRegex(RuntimeError, f"was told {request.size - 1} bytes were received after {request.size}"):
                request.on_received(request.size - 1)
            checked.append(request.size)
            request.complete()

        Slide.open_remote_slide(f"test:{JPEG}", network_fn=network_fn)
        self.assertEqual(len(checked), OPENING_REQUESTS)

class RemoteSlideTest(unittest.TestCase):
    def assert_reads_as_local(self, slide: Slide.Slide, name: str) -> None:
        local = Slide.open_slide(str(goldens() / name))
        self.assertEqual(repr(slide.get_info()[1]), repr(local.get_info()[1]))
        for tile in range(TILES):
            with self.subTest(tile=tile):
                pixels, info = slide.read_tile(TOP_LAYER, tile)
                expected, expected_info = local.read_tile(TOP_LAYER, tile)
                self.assertTrue(info.resident)
                self.assertEqual(info.z_planes, expected_info.z_planes)
                self.assertEqual(pixels.tobytes(), expected.tobytes())
                self.assertEqual(slide.get_tile(TOP_LAYER, tile)[0], local.get_tile(TOP_LAYER, tile)[0])

    def test_a_remote_slide_reads_as_its_local_copy_its_reads_waiting_for_their_tiles(self) -> None:
        for name in (JPEG, STACK):
            with self.subTest(slide=name):
                self.assert_reads_as_local(Slide.open_remote_slide(remote_url(name)), name)

    def test_read_tile_given_a_callback_returns_at_once_and_calls_it_with_the_read(self) -> None:
        slide = Slide.open_remote_slide(remote_url(JPEG))
        local = Slide.open_slide(str(goldens() / JPEG))
        done: list[Future[TileRead]] = []
        finished = threading.Event()

        def callback(future: Future[TileRead]) -> None:
            done.append(future)
            if len(done) == 2:
                finished.set()

        slide.read_tile(TOP_LAYER, 5, callback=callback)   # both return at once
        slide.async_read_tile(TOP_LAYER, 6, callback)
        self.assertTrue(finished.wait(PATIENCE_SECONDS))
        read = {int(future.result()[1].global_index): future.result() for future in done}
        for tile in (5, 6):
            expected, expected_info = local.read_tile(TOP_LAYER, tile)
            pixels, info = read[int(expected_info.global_index)]
            self.assertEqual(pixels.tobytes(), expected.tobytes())

    def test_a_slide_given_its_own_network_function_takes_fewer_requests_than_tiles(self) -> None:
        url = remote_url(JPEG)
        requests: list[tuple[int, int]] = []

        def network_fn(request: Slide.FetchRequest) -> None:
            requests.append((request.offset, request.size))
            destination = request.destination
            # The view holds the request, and through it the slide's cache, however long it is kept.
            self.assertIs(destination.obj, request)
            remote.fetch_range(url, request.offset, request.size, destination)
            request.complete()

        # A source Iris.remote does not serve, so the slide's reads return what the C++ library's do and
        # this test's network function alone fetches.
        slide = Slide.open_remote_slide(f"test:{JPEG}", network_fn=network_fn)
        self.assertEqual(len(requests), OPENING_REQUESTS)
        for tile in range(TILES):
            self.assertFalse(slide.get_tile_read_info(TOP_LAYER, tile).resident)
        while Slide.fetch_tiles(slide, network_fn):
            self.assertLessEqual(len(requests), OPENING_REQUESTS + TILES)
        tile_requests = len(requests) - OPENING_REQUESTS
        self.assertGreater(tile_requests, 0)
        self.assertLess(tile_requests, TILES)
        self.assert_reads_as_local(slide, JPEG)

    def test_opening_waits_for_a_network_function_completing_on_another_python_thread(self) -> None:
        golden = (goldens() / JPEG).read_bytes()
        threads: list[threading.Thread] = []

        def complete_later(request: Slide.FetchRequest) -> None:
            request.destination[:] = golden[request.offset:request.offset + request.size]
            request.complete()

        def network_fn(request: Slide.FetchRequest) -> None:
            # The open waits with the interpreter lock released, so this thread can run and complete it.
            thread = threading.Thread(target=complete_later, args=(request,))
            threads.append(thread)
            thread.start()

        slide = Slide.open_remote_slide(f"test:{JPEG}", network_fn=network_fn)
        for thread in threads:
            thread.join()
        self.assertEqual(len(threads), OPENING_REQUESTS)
        self.assertEqual(repr(slide.get_info()[1]), repr(Slide.open_slide(str(goldens() / JPEG)).get_info()[1]))
    def test_a_slide_given_its_own_network_function_fetches_only_through_it_even_from_a_url(self) -> None:
        golden = (goldens() / JPEG).read_bytes()

        def network_fn(request: Slide.FetchRequest) -> None:
            request.destination[:] = golden[request.offset:request.offset + request.size]
            request.complete()

        with RangeHost(golden) as host:
            slide = Slide.open_remote_slide(host.url, network_fn=network_fn)
            # The caller fetches for it: the read returns at once, its tile not yet arrived, and the
            # module's own network function asks the host for nothing.
            self.assertFalse(slide.get_tile_read_info(TOP_LAYER, 0).resident)
            self.assertEqual(host.requests, 0)
    def test_a_slide_asks_for_one_request_a_run_of_wanted_tiles_and_says_which_tiles_arrived(self) -> None:
        golden = (goldens() / JPEG).read_bytes()

        def local(request: Slide.FetchRequest) -> None:
            """The test's own network function: the bytes from the golden's local copy."""
            request.destination[:] = golden[request.offset:request.offset + request.size]
            request.complete()

        # Where each top-layer tile lies in the file, from a slide whose requests carry one tile each.
        spans: dict[int, tuple[int, int]] = {}
        current = [0]

        def record(request: Slide.FetchRequest) -> None:
            spans[current[0]] = (request.offset, request.size)
            local(request)
        found = Slide.open_remote_slide(f"test:{JPEG}", network_fn=local, request_least=0, request_most=1)
        for tile in range(TILES):
            current[0] = tile
            self.assertFalse(found.get_tile_read_info(TOP_LAYER, tile).resident)   # queued
            self.assertTrue(Slide.fetch_tiles(found, record))
        by_offset = sorted(spans, key=lambda tile: spans[tile][0])

        def back_to_back(first: int, second: int) -> bool:
            return spans[first][0] + spans[first][1] == spans[second][0]
        start = next((at for at in range(len(by_offset) - 4)
                      if all(back_to_back(by_offset[at + k], by_offset[at + k + 1]) for k in range(4))), None)
        if start is None:
            self.fail("the golden's top layer holds no five tiles back to back")
        # Two runs of two wanted tiles with a free tile between: one request a run, each carrying its two
        # tiles, where a request padded to its least would take both runs and the free tile between.
        first_run, free, second_run = by_offset[start:start + 2], by_offset[start + 2], by_offset[start + 3:start + 5]
        slide = Slide.open_remote_slide(f"test:{JPEG}", network_fn=local,
                                        keep_retrieved_tile_indices=True)
        for tile in first_run + second_run:
            self.assertFalse(slide.get_tile_read_info(TOP_LAYER, tile).resident)   # queued
        held: list[Slide.FetchRequest] = []
        while Slide.fetch_tiles(slide, held.append):
            self.assertLessEqual(len(held), 2)
        self.assertEqual([request.tiles for request in held], [2, 2])
        for request in held:
            local(request)
        for tile in first_run + second_run:
            self.assertTrue(slide.get_tile_read_info(TOP_LAYER, tile).resident)
        self.assertFalse(slide.get_tile_read_info(TOP_LAYER, free).resident)
        # The tiles that arrived, drained on this thread in one call, as (layer, tile).
        drained: list[list[tuple[int, int]]] = []
        Slide.drain_on_received_callbacks(slide, drained.append)
        self.assertEqual(drained, [[(TOP_LAYER, tile) for tile in first_run + second_run]])
        Slide.drain_on_received_callbacks(slide, drained.append)   # nothing arrived since: no call
        self.assertEqual(len(drained), 1)

    def test_a_tile_that_left_the_view_is_let_go_and_reported_before_any_request_carries_it(self) -> None:
        # RTM Phantom_10
        golden = (goldens() / JPEG).read_bytes()
        asked: list[int] = []

        def local(request: Slide.FetchRequest) -> None:
            """The test's own network function: the bytes from the golden's local copy, each request's tiles counted."""
            asked.append(request.tiles)
            request.destination[:] = golden[request.offset:request.offset + request.size]
            request.complete()
        # Requests of one tile each, so the tiles fetched are the requests' count.
        slide = Slide.open_remote_slide(f"test:{JPEG}", network_fn=local, request_least=0, request_most=1)
        asked.clear()   # the opening's requests, which carry no tile
        left, kept, panned_to = 0, 1, 2
        for tile in (left, kept):
            self.assertFalse(slide.get_tile_read_info(TOP_LAYER, tile).resident)   # queued
        released: list[list[tuple[int, int]]] = []
        view = [(TOP_LAYER, kept), (TOP_LAYER, panned_to)]
        Slide.want_tiles(slide, view, released.append)
        self.assertEqual(released, [])   # nothing let go before a fetch reaches the queue
        while Slide.fetch_tiles(slide, local):
            self.assertLessEqual(len(asked), TILES)
        self.assertEqual(asked, [1, 1])   # the kept tile and the one the pan wanted, never the tile that left
        Slide.want_tiles(slide, view, released.append)
        self.assertEqual(released, [[(TOP_LAYER, left)]])
        for tile in (kept, panned_to):
            self.assertTrue(slide.get_tile_read_info(TOP_LAYER, tile).resident)
        with self.assertRaisesRegex(RuntimeError, f"tile {TILES} of layer {TOP_LAYER}"):
            Slide.want_tiles(slide, [(TOP_LAYER, TILES)], released.append)

    def test_a_refusal_names_the_source_only_up_to_its_query_or_fragment(self) -> None:
        # RTM Phantom_11
        shown = "ftp://host/slide.iris"
        for source in (shown + "?X-Amz-Signature=secret-7f3a", shown + "#case-1234", "ftp://reader:pass-91c2@host/slide.iris",
                       "ftp://reader:p@ss-91c2@host/slide.iris"):
            with self.subTest(source=source):
                with self.assertRaises(ValueError) as refused:
                    Slide.open_remote_slide(source)
                self.assertIn(shown, str(refused.exception))
                self.assertNotIn("secret-7f3a", str(refused.exception))
                self.assertNotIn("case-1234", str(refused.exception))
                self.assertNotIn("pass-91c2", str(refused.exception))
        with RangeHost(b"\x5a" * 4096) as host:
            with self.assertRaises(RuntimeError) as refused:
                Slide.open_remote_slide(f"{host.url}?X-Amz-Signature=secret-7f3a")
            self.assertIn(host.url, str(refused.exception))
            self.assertNotIn("secret-7f3a", str(refused.exception))
            # A query http.client refuses: a space in it.
            with self.assertRaises(ValueError) as invalid:
                remote.fetch_range(f"{host.url}?X-Amz-Signature=secret 7f3a", 0, 1, memoryview(bytearray(1)))
            self.assertIn(host.url, str(invalid.exception))
            self.assertNotIn("secret", str(invalid.exception))
            self.assertIsNone(invalid.exception.__cause__)

    def test_reads_on_one_thread_share_one_connection_to_the_host(self) -> None:
        with RangeHost((goldens() / JPEG).read_bytes()) as host:
            self.assert_reads_as_local(Slide.open_remote_slide(host.url), JPEG)
            self.assertGreater(host.requests, OPENING_REQUESTS)
            self.assertEqual(host.connections, 1)

    def test_a_connection_the_host_closed_while_idle_is_replaced_and_the_reads_go_on(self) -> None:
        with RangeHost((goldens() / JPEG).read_bytes(), close_when_idle=True) as host:
            self.assert_reads_as_local(Slide.open_remote_slide(host.url), JPEG)
            self.assertEqual(host.connections, host.requests)

    # RTM Phantom_09
    def test_a_reply_cut_short_lands_the_tiles_that_came_and_the_retry_asks_only_for_the_rest(self) -> None:
        golden = (goldens() / JPEG).read_bytes()
        local = Slide.open_slide(str(goldens() / JPEG))
        # The top layer's tiles in file order, each stream found once in the file.
        placed = sorted((golden.find(local.get_tile(TOP_LAYER, tile)[0]), tile) for tile in range(TILES))
        offsets = [offset for offset, _ in placed]
        self.assertNotIn(-1, offsets)
        self.assertEqual(len(set(offsets)), TILES, "two tiles share a stream, so their file order is unknown")
        # A request size of the first half of the layer in file order: the read of its first tile is a lone
        # read, padded toward the end of the file to that size, so the tile leads its request.
        first_offset, first_tile = placed[0]
        size = offsets[TILES // 2] - first_offset
        # The third GET is the first request for tiles, after the opening's two; the host sends half of it.
        # The retry lands in the bytes the cut request reserved, so the cache's default room suffices.
        with RangeHost(golden, cut_get=OPENING_REQUESTS + 1) as host:
            slide = Slide.open_remote_slide(host.url, request_least=size, request_most=size)
            with self.assertRaisesRegex(RuntimeError, "answered the range"):
                slide.read_tile(TOP_LAYER, first_tile)   # the link drops mid-reply, and the read says so
            cut_first, cut_last = host.ranges[OPENING_REQUESTS]
            self.assertEqual(cut_first, first_offset)
            # Its tile came in the half that arrived and landed as it came: read again, it asks for nothing.
            _, info = slide.read_tile(TOP_LAYER, first_tile)
            self.assertTrue(info.resident)
            self.assertEqual(len(host.ranges), OPENING_REQUESTS + 1)

            self.assert_reads_as_local(slide, JPEG)
            # The request after the cut asked only for what had not landed: from within the half that came,
            # past the cut request's start, to the same last byte.
            retry_first, retry_last = host.ranges[OPENING_REQUESTS + 1]
            self.assertGreater(retry_first, cut_first)
            self.assertLessEqual(retry_first, cut_first + host.cut_bytes)
            self.assertEqual(retry_last, cut_last)

    def test_a_request_size_given_one_bound_alone_is_refused_naming_it(self) -> None:
        def never(request: Slide.FetchRequest) -> None:
            self.fail("a request size refused asks for nothing")
        with self.assertRaisesRegex(ValueError, REFUSAL + "only request_least was given"):
            Slide.open_remote_slide(f"test:{JPEG}", network_fn=never, request_least=4096)
        with self.assertRaisesRegex(ValueError, REFUSAL + "only request_most was given"):
            Slide.open_remote_slide(f"test:{JPEG}", network_fn=never, request_most=4096)
        # open_remote_slide refuses it before it asks the host anything.
        with RangeHost((goldens() / JPEG).read_bytes()) as host:
            with self.assertRaisesRegex(ValueError, REFUSAL + "only request_least was given"):
                Slide.open_remote_slide(host.url, request_least=4096)
            self.assertEqual(host.requests, 0)

    def test_a_url_of_another_scheme_is_refused_naming_it(self) -> None:
        url = "file:///slides/remote.iris"
        with self.assertRaisesRegex(ValueError, re.escape(url)):
            Slide.open_remote_slide(url)

    def test_a_host_that_does_not_serve_byte_ranges_is_refused_naming_it(self) -> None:
        body = (goldens() / JPEG).read_bytes()

        class WholeFileOnly(http.server.BaseHTTPRequestHandler):
            def do_HEAD(self) -> None:
                self.send_response(200)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()

            def do_GET(self) -> None:
                self.do_HEAD()
                try:
                    self.wfile.write(body)
                except (BrokenPipeError, ConnectionResetError):
                    # Expected: the slide refuses the reply at its status line and hangs up mid-body.
                    self.close_connection = True

            def log_message(self, format: str, *args: object) -> None:   # the test's output stays its own
                pass

        with http.server.ThreadingHTTPServer(("127.0.0.1", 0), WholeFileOnly) as server:
            threading.Thread(target=server.serve_forever, daemon=True).start()
            url = f"http://127.0.0.1:{server.server_address[1]}/{JPEG}"
            try:
                with self.assertRaisesRegex(RuntimeError, re.escape(url) + ".*status 200"):
                    Slide.open_remote_slide(url)
            finally:
                server.shutdown()


if __name__ == "__main__":
    unittest.main()
