"""Loopback-only desktop client and shared camera tests."""
import http.client
from functools import partial
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import threading
import unittest
from unittest.mock import patch

from brain import media
from brain.client import Client, HEADERS, validate_state
from brain.devices import Device
from brain.runtime import Runtime
from brain.service import Service
from brain.video import VideoHub, VideoOffline
from tools.test_service import Boards, Clock, wait_until


class Source:
    def __init__(self):
        self.opened = []
        self.closed = []
        self.sequence = 0

    def __call__(self, addr, settings, cancel, publish):
        self.opened.append(settings)
        try:
            while not cancel.wait(.015):
                self.sequence += 1
                publish(b"\xff\xd8" + str(self.sequence).encode() + b"\xff\xd9", "")
        finally:
            self.closed.append(settings)


class Session:
    def __init__(self, source, port=0):
        self.boards = Boards()
        self.runtime = Runtime("192.168.1.2", "192.168.1.3",
                               device_factory=partial(Device, request=self.boards),
                               video_factory=partial(VideoHub, source=source))
        self.server = Service(self.runtime, port=port)
        self.port = self.server.server_port
        self.thread = threading.Thread(target=self.server.serve_forever, args=(.02,), daemon=True)
        self.thread.start()
        self.hub = self.runtime.video
        wait_until(lambda: self.runtime.state()["camera"]["live"])

    def close(self):
        if self.thread.is_alive():
            self.server.shutdown()
            self.thread.join(1)
            self.server.server_close()


class Viewer:
    def __init__(self, port, settings=("320", True, "22")):
        self.settings = settings
        self.selected = []
        self.received = []
        self.error = None
        self.cancel = threading.Event()
        self.client = Client(port)
        self.client.poll()
        self.client.start()
        self.thread = threading.Thread(target=self.run, daemon=True)
        self.thread.start()

    def run(self):
        try:
            self.client.video(self.client.boards[1].generation, self.settings, self.cancel,
                              lambda data, stats: self.received.append(data), self.selected.append)
        except (OSError, http.client.HTTPException) as exc:
            self.error = exc

    def close(self):
        self.cancel.set()
        self.client.close()
        self.thread.join(1)
        if self.thread.is_alive():
            raise AssertionError("preview thread still running")


class ClientTests(unittest.TestCase):
    def setUp(self):
        self.source = Source()
        self.session = Session(self.source)
        self.addCleanup(self.session.close)

    def viewer(self, *args):
        viewer = Viewer(self.session.port, *args)
        self.addCleanup(viewer.close)
        wait_until(lambda: viewer.received)
        return viewer

    def test_age_protocol_and_generation(self):
        clock = Clock()
        client = Client(self.session.port, clock)
        client.poll()
        first = client.boards[0].snapshot()
        self.assertTrue(first["live"])
        clock.now = 1.25
        self.assertAlmostEqual(client.boards[0].snapshot()["age"], first["age"] + 1.25)
        clock.now = 2
        self.assertFalse(client.snapshots()["connected"])
        self.assertFalse(client.boards[0].snapshot()["status"])
        for update in ({"version": 2}, {"instance_id": ""}, {"camera": {}}, {"robot": None}):
            with self.assertRaises(ValueError):
                validate_state({**self.session.runtime.state(), **update})
        client.state["robot"]["generation"] += 1
        with self.assertRaises(ValueError):
            client.poll()

    def test_two_viewers_share_first_mode_and_last_releases(self):
        first = self.viewer()
        second = self.viewer(("640", False, "12"))
        self.assertEqual(second.selected, [list(first.settings)])
        self.assertEqual(self.session.hub.info()["viewers"], 2)
        first.close()
        wait_until(lambda: self.session.hub.info()["viewers"] == 1)
        size = len(second.received)
        wait_until(lambda: len(second.received) > size)
        self.assertEqual(len(self.source.opened), 1)
        self.assertFalse(self.source.closed)
        second.close()
        wait_until(lambda: self.session.hub.worker is None)
        self.assertEqual(self.source.closed, self.source.opened)
        self.assertIsNone(self.session.hub.latest)
        self.assertTrue(self.session.runtime.state()["robot"]["live"])
        for i in range(2):
            third = self.viewer(("160", False, "34"))
            self.assertEqual(third.selected[0], list(third.settings))
            third.close()
            wait_until(lambda: self.session.hub.worker is None)
        self.assertEqual(len(self.source.closed), 3)

    def test_slow_consumer_skips_old_frames(self):
        hub = self.session.hub
        with hub.subscribe(0, ("320", True, "22")) as (token, settings):
            first = hub.next_frame(token, None, lambda: False)
            fast = self.viewer()
            wait_until(lambda: len(fast.received) >= 5)
            latest = hub.next_frame(token, first, lambda: False)
            # The cached first frame may also be the fast viewer's first frame.
            self.assertGreaterEqual(int(latest[0][2:-2]) - int(first[0][2:-2]), 4)
            self.assertEqual(len(self.source.opened), 1)
            fast.close()
        wait_until(lambda: hub.worker is None)

    def test_offline_and_restart(self):
        viewer = self.viewer()
        old_id = viewer.client.boards[1].generation
        self.session.close()
        wait_until(lambda: not viewer.client.snapshots()["connected"])
        wait_until(lambda: not viewer.thread.is_alive())
        self.assertFalse(viewer.client.boards[0].snapshot()["status"])
        self.assertIsNone(self.session.hub.worker)
        other = Session(self.source, self.session.port)
        self.addCleanup(other.close)
        wait_until(lambda: viewer.client.snapshots()["connected"])
        self.assertNotEqual(viewer.client.boards[1].generation, old_id)
        self.assertEqual(other.hub.info()["viewers"], 0)

    def test_camera_reset_ends_old_subscription(self):
        viewer = self.viewer()
        dev = self.session.runtime.devices["camera"]
        dev.reset("192.168.1.4")
        wait_until(lambda: not viewer.thread.is_alive())
        wait_until(lambda: self.session.hub.worker is None)
        self.assertIsNone(self.session.hub.latest)
        self.assertEqual(self.session.hub.info()["viewers"], 0)
        self.assertTrue(self.session.runtime.state()["robot"]["live"])
        with self.assertRaises(VideoOffline):
            with self.session.hub.subscribe(0, viewer.settings):
                self.fail("stale generation")
        wait_until(lambda: self.session.runtime.state()["camera"]["live"])
        self.viewer()
        self.assertEqual(len(self.source.opened), 2)

    def test_reject_stale_instance_invalid_mode_and_no_headers(self):
        headers = {**HEADERS, "X-Wheel-Instance": self.session.runtime.instance_id, "X-Wheel-Generation": "0"}
        for request_headers, query, expected in (({}, "", 403), (HEADERS, "", 409),
                ({**headers, "X-Wheel-Generation": "4"}, "", 503), (headers, "?width=123", 400),
                (headers, "?mode=test", 400), (headers, "?width=", 400),
                (headers, "?width=320&width=160", 400), (headers, "?unknown=1", 400)):
            conn = http.client.HTTPConnection("127.0.0.1", self.session.port, timeout=1)
            try:
                conn.request("GET", "/v1/stream.mjpg" + query, headers=request_headers)
                with conn.getresponse() as r:
                    self.assertEqual(r.status, expected)
            finally:
                conn.close()
        self.assertEqual(self.source.opened, [])

    def test_incomplete_frame_is_not_delivered(self):
        def incomplete(addr, settings, cancel, publish):
            publish(b"\xff\xd8truncated", "")

        self.session.hub.source = incomplete
        viewer = Viewer(self.session.port)
        self.addCleanup(viewer.close)
        wait_until(lambda: not viewer.thread.is_alive())
        self.assertIsInstance(viewer.error, OSError)
        self.assertFalse(viewer.received)
        self.assertIsNone(self.session.hub.latest)
        self.assertEqual(self.session.hub.info()["viewers"], 0)

    def test_close_while_waiting_for_first_frame(self):
        self.session.hub.source = lambda addr, settings, cancel, publish: cancel.wait(10)
        viewer = Viewer(self.session.port)
        self.addCleanup(viewer.close)
        wait_until(lambda: self.session.hub.info()["viewers"] == 1)
        viewer.close()
        wait_until(lambda: self.session.hub.worker is None)
        self.assertEqual(self.session.hub.info()["viewers"], 0)

    def test_camera_http_continuous_then_single(self):
        requests = []
        jpeg = b"\xff\xd8example\xff\xd9"
        stop = threading.Event()

        class Camera(BaseHTTPRequestHandler):
            def log_message(self, *_):
                pass

            def do_GET(self):
                requests.append(self.path)
                self.send_response(200)
                if self.path.startswith("/capture.jpg?"):
                    self.send_header("Content-Length", str(len(jpeg)))
                    self.end_headers()
                    self.wfile.write(jpeg)
                    return
                self.send_header("Content-Type", "multipart/x-mixed-replace; boundary=wheelcam")
                self.end_headers()
                try:
                    while not stop.wait(.02):
                        self.wfile.write(b"\r\n--wheelcam\r\nContent-Type: image/jpeg\r\n"
                                         b"Content-Length: %d\r\n\r\n" % len(jpeg) + jpeg)
                except OSError:
                    pass

        with ThreadingHTTPServer(("127.0.0.1", 0), Camera) as camera:
            worker = threading.Thread(target=camera.serve_forever, args=(.02,), daemon=True)
            worker.start()
            addr = f"127.0.0.1:{camera.server_port}"
            self.session.hub.source = lambda _, *args: media.video(addr, *args)
            try:
                # Exercise the production HTTP reader without contacting a real board.
                with patch("brain.devices.DEFAULT_USER", "test"), patch("brain.devices.DEFAULT_PASS", "test"):
                    a, b = self.viewer(), self.viewer()
                    self.assertEqual(a.received[0], jpeg)
                    self.assertEqual(b.received[0], jpeg)
                    a.close()
                    b.close()
                    wait_until(lambda: self.session.hub.worker is None)
                    self.assertEqual(requests, ["/stream.mjpg?width=320&quality=22"])
                    c = self.viewer(("160", False, "34"))
                    wait_until(lambda: len(c.received) >= 3)
                    c.close()
                    wait_until(lambda: self.session.hub.worker is None)
                    self.assertEqual(set(c.received), {jpeg})
                    self.assertEqual(set(requests[1:]), {"/capture.jpg?width=160&quality=34"})
            finally:
                stop.set()
                camera.shutdown()
                worker.join(1)
