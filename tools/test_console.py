"""Offline checks for the local dashboard. No network access outside loopback."""
import array
import http.client
import json
import threading
import unittest
from unittest.mock import patch

from brain.console import ConsoleServer, Device, media_path, parse_host, pcm_parts


class ConsoleTests(unittest.TestCase):
    def test_device_names_and_fixed_ports(self):
        for name in ("wheelcam.local", "wheelrobot.local", "192.168.3.12"):
            self.assertEqual(parse_host(name), name)
        for name in ("127.0.0.1", "localhost", "http://192.168.3.12", "192.168.3.12:8081", "8.8.8.8"):
            with self.assertRaises(ValueError):
                parse_host(name)

    def test_media(self):
        self.assertEqual(media_path("/stream.mjpg", {}), "/stream.mjpg?width=320&quality=22")
        for path, query in (("/api/status", {}), ("/audio.pcm", {"slot": ["invalid"]}),
                            ("/capture.jpg", {"width": ["1024"]})):
            with self.assertRaises(ValueError):
                media_path(path, query)

    def test_pcm_split_preserves_samples(self):
        pcm = array.array("h", [1000]*165000)
        pcm[63680:64000] = array.array("h", [0]*320)
        chunks = list(pcm_parts(pcm.tobytes()))
        self.assertEqual(len(chunks[0]), 128000)
        self.assertTrue(all(0 < len(c) <= 160000 and len(c) % 2 == 0 for c in chunks))
        self.assertEqual(b"".join(chunks), pcm.tobytes())

    def setUp(self):
        self.devices = {k: Device(k, name) for k, name in
                        (("robot", "wheelrobot.local"), ("camera", "wheelcam.local"))}
        self.server = ConsoleServer(0, self.devices)
        self.addCleanup(self.server.server_close)
        worker = threading.Thread(target=self.server.serve_forever, args=(.02,), daemon=True)
        worker.start()
        self.addCleanup(self.server.shutdown)

    def call(self, path, body=None, headers=None):
        client = http.client.HTTPConnection(*self.server.server_address, timeout=2)
        try:
            client.request("GET" if body is None else "POST", path, body,
                           {"X-Wheel-Console": "1"} if headers is None else headers)
            r = client.getresponse()
            return r.status, r.read()
        finally:
            client.close()

    def test_origin_and_routes(self):
        self.assertEqual(self.call("/")[0], 200)
        for headers in ({}, {"X-Wheel-Console": "1", "Origin": "http://example.org"}):
            self.assertEqual(self.call("/state", headers=headers)[0], 403)
        self.assertEqual(self.call("/api/ota/enter", b"")[0], 404)
        self.assertEqual(self.call("/play", b"1")[0], 400)
        self.assertEqual(self.call("/play", b"12")[0], 502)

    def test_connect_atomic(self):
        data = {"camera": "invalid", "robot": "192.168.1.1"}
        self.assertEqual(self.call("/connect", json.dumps(data))[0], 400)
        self.assertEqual(self.devices["robot"].host, "wheelrobot.local")
        data["camera"] = "192.168.1.2"
        self.assertEqual(self.call("/connect", json.dumps(data))[0], 200)
        state = json.loads(self.call("/state")[1])
        self.assertEqual(state["camera"]["host"], data["camera"])
        self.assertFalse(state["camera"]["live"])

    @patch("brain.console.api", return_value={"ok": True})
    def test_audio_targets_camera_only(self, api):
        with patch.object(self.devices["camera"], "app", return_value="192.168.1.2:8081"):
            self.assertEqual(self.call("/play", b"1234")[0], 200)
            self.assertEqual(api.call_args.args[0], "192.168.1.2:8081")
            self.assertEqual(api.call_args.args[3], "/api/audio/play")
            self.assertEqual(api.call_args.kwargs["raw"], b"1234")
            self.assertEqual(self.call("/stop", b"")[0], 200)
            self.assertEqual(api.call_args.args[3], "/api/audio/stop")
