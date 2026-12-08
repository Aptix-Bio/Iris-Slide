# RTM Phantom_01, Phantom_04, Phantom_06
"""A remote slide read over HTTP through its phantom (PhantomSlide_20, ARCHITECTURE D13), against the
installed module: open_remote_slide and its reads, which wait for their tiles; read_tile given a
callback; a phantom driven by the caller's own transport; the module transport's one connection per
thread and host, and its replacing one the host closed while idle; and a host that does not serve
byte ranges.

The slides are the hosted decode goldens, read over HTTP from IRIS_SLIDE_REMOTE (the hosted folder
unless it is set, a local RustFS server, say) and compared with the copies the Python build's
python_goldens_fetch test puts in IRIS_SLIDE_GOLDENS.
"""
import http.server
import os
import re
import threading
import unittest
from concurrent.futures import Future
from pathlib import Path
from types import TracebackType

import numpy
import numpy.typing

from Iris import Slide, remote

HOSTED = "https://examples.iris.aptix.bio/decode-goldens"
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
    return f"{os.environ.get('IRIS_SLIDE_REMOTE', HOSTED)}/{name}"


def goldens() -> Path:
    folder = os.environ.get("IRIS_SLIDE_GOLDENS")
    if not folder:
        raise RuntimeError("IRIS_SLIDE_GOLDENS is unset; the Python build's python_goldens_fetch test sets it")
    return Path(folder)


class RangeHost:
    """A local HTTP/1.1 host serving one file's byte ranges at url, counting the TCP connections it
    accepts and the requests it answers. With close_when_idle it closes each connection after its
    reply without saying so, as a host does once a connection's idle timeout passes."""

    def __init__(self, body: bytes, *, close_when_idle: bool = False) -> None:
        self.connections = 0
        self.requests = 0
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
                self.send_response(206)
                self.send_header("Content-Range", f"bytes {first}-{last}/{len(body)}")
                self.send_header("Content-Length", str(last + 1 - first))
                self.end_headers()
                self.wfile.write(body[first:last + 1])
                self.close_connection = close_when_idle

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

    def test_a_phantom_driven_by_its_own_transport_takes_fewer_requests_than_tiles(self) -> None:
        url = remote_url(JPEG)
        requests: list[tuple[int, int]] = []

        def fetch(request: Slide.FetchRequest) -> None:
            requests.append((request.offset, request.size))
            destination = request.destination
            # The view holds the request, and through it the phantom's arena, however long it is kept.
            self.assertIs(destination.obj, request)
            remote.fetch_range(url, request.offset, request.size, destination)
            request.complete()

        # A source the module's transport does not serve, so the slide's reads return what the C++
        # library's do and this test's transport alone fetches.
        phantom = Slide.create_phantom(f"test:{JPEG}", remote.content_length(url))
        slide = Slide.get_phantom_slide(phantom)
        while slide is None:
            self.assertTrue(Slide.fetch_missing(phantom, fetch))
            slide = Slide.get_phantom_slide(phantom)
        self.assertEqual(len(requests), OPENING_REQUESTS)
        for tile in range(TILES):
            self.assertFalse(slide.get_tile_read_info(TOP_LAYER, tile).resident)
        requested = Slide.fetch_missing(phantom, fetch)
        while requested:
            self.assertLessEqual(len(requests), OPENING_REQUESTS + TILES)
            requested = Slide.fetch_missing(phantom, fetch)
        tile_requests = len(requests) - OPENING_REQUESTS
        self.assertGreater(tile_requests, 0)
        self.assertLess(tile_requests, TILES)
        self.assert_reads_as_local(slide, JPEG)

    def test_a_phantom_carrying_many_requests_asks_for_one_request_a_run_of_wanted_tiles(self) -> None:
        golden = (goldens() / JPEG).read_bytes()

        def local(request: Slide.FetchRequest) -> None:
            """The test's own transport: the bytes from the golden's local copy."""
            request.destination[:] = golden[request.offset:request.offset + request.size]
            request.complete()

        def opened(phantom: Slide.Phantom) -> Slide.Slide:
            slide = Slide.get_phantom_slide(phantom)
            while slide is None:
                self.assertTrue(Slide.fetch_missing(phantom, local))
                slide = Slide.get_phantom_slide(phantom)
            return slide

        # Where each top-layer tile lies in the file, from a phantom whose requests carry one tile each.
        spans: dict[int, tuple[int, int]] = {}
        current = [0]

        def record(request: Slide.FetchRequest) -> None:
            spans[current[0]] = (request.offset, request.size)
            local(request)
        finder = Slide.create_phantom(f"test:{JPEG}", len(golden), request_least=0, request_most=1)
        found = opened(finder)
        for tile in range(TILES):
            current[0] = tile
            self.assertFalse(found.get_tile_read_info(TOP_LAYER, tile).resident)   # queued
            self.assertTrue(Slide.fetch_missing(finder, record))
        by_offset = sorted(spans, key=lambda tile: spans[tile][0])

        def back_to_back(first: int, second: int) -> bool:
            return spans[first][0] + spans[first][1] == spans[second][0]
        start = next((at for at in range(len(by_offset) - 4)
                      if all(back_to_back(by_offset[at + k], by_offset[at + k + 1]) for k in range(4))), None)
        if start is None:
            self.fail("the golden's top layer holds no five tiles back to back")
        # Two runs of two wanted tiles with a free tile between: one request a run, each carrying its two
        # tiles, where a phantom carrying one request at a time takes both runs and pads past them.
        first_run, free, second_run = by_offset[start:start + 2], by_offset[start + 2], by_offset[start + 3:start + 5]
        phantom = Slide.create_phantom(f"test:{JPEG}", len(golden), in_flight=Slide.RequestsInFlight.MANY)
        slide = opened(phantom)
        for tile in first_run + second_run:
            self.assertFalse(slide.get_tile_read_info(TOP_LAYER, tile).resident)   # queued
        held: list[Slide.FetchRequest] = []
        while Slide.fetch_missing(phantom, held.append):
            self.assertLessEqual(len(held), 2)
        self.assertEqual([request.tiles for request in held], [2, 2])
        for request in held:
            local(request)
        for tile in first_run + second_run:
            self.assertTrue(slide.get_tile_read_info(TOP_LAYER, tile).resident)
        self.assertFalse(slide.get_tile_read_info(TOP_LAYER, free).resident)

    def test_reads_on_one_thread_share_one_connection_to_the_host(self) -> None:
        with RangeHost((goldens() / JPEG).read_bytes()) as host:
            self.assert_reads_as_local(Slide.open_remote_slide(host.url), JPEG)
            self.assertGreater(host.requests, OPENING_REQUESTS)
            self.assertEqual(host.connections, 1)

    def test_a_connection_the_host_closed_while_idle_is_replaced_and_the_reads_go_on(self) -> None:
        with RangeHost((goldens() / JPEG).read_bytes(), close_when_idle=True) as host:
            self.assert_reads_as_local(Slide.open_remote_slide(host.url), JPEG)
            self.assertEqual(host.connections, host.requests)

    def test_a_request_size_given_one_bound_alone_is_refused_naming_it(self) -> None:
        with self.assertRaisesRegex(ValueError, REFUSAL + "only request_least was given"):
            Slide.create_phantom(f"test:{JPEG}", 1 << 20, request_least=4096)
        with self.assertRaisesRegex(ValueError, REFUSAL + "only request_most was given"):
            Slide.create_phantom(f"test:{JPEG}", 1 << 20, request_most=4096)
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
                    # Expected: the phantom refuses the reply at its status line and hangs up mid-body.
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
