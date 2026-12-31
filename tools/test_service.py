"""Offline RobotBrain lifecycle and loopback API tests."""
from functools import partial
import http.client
import json
import threading
import time
import unittest
from unittest.mock import Mock

from brain.devices import Device
from brain.runtime import Runtime
from brain.service import Service
from tools.robot_loop import RobotError


class Clock:
    def __init__(self):
        self.now = 0

    def __call__(self):
        return self.now


class Boards:
    """Only implement read endpoints. No LAN, credentials or hardware."""

    def __init__(self):
        self.calls = []
        self.roles = {"robot": "app", "camera": "app"}
        self.t_ms = 1000

    def __call__(self, addr, user, password, path, *, timeout):
        self.calls.append((addr, user, password, path))
        board = "camera" if addr.endswith(":8081") else "robot"
        role = self.roles[board]
        identity = {"board": "camera", "port": 8081} if board == "camera" else {}
        if role == "boot" and path == "/api/health":
            return {**identity, "ok": True, "role": role, "boot_id": "A"}
        if role != "app":
            raise RobotError("unavailable")
        if path == "/api/status":
            ready = {"robot_ready": True} if board == "robot" else {"camera_ready": True}
            return {**identity, **ready, "role": role, "uptime_ms": self.t_ms}
        if board == "robot" and path == "/api/telemetry":
            return {"role": role, "t_ms": self.t_ms, "angle": -45, "speed": 0,
                    "yaw_angle": 1, "gyro": 0, "yaw_gyro": 0, "balancing": False}
        raise AssertionError(path)


def wait_until(predicate):
    deadline = time.monotonic() + 3
    while not predicate():
        if time.monotonic() >= deadline:
            raise AssertionError("timed out waiting for poll")
        time.sleep(.01)


class DeviceTests(unittest.TestCase):
    def setUp(self):
        self.clock = Clock()
        self.boards = Boards()

    def device(self, board="robot", **kwargs):
        return Device(board, "192.168.1.2", clock=self.clock,
                      request=kwargs.pop("request", self.boards), **kwargs)

    def test_on_demand_behavior_for_legacy_console(self):
        dev = self.device()
        dev.poll()
        self.assertFalse(self.boards.calls)
        self.assertIsNone(dev.snapshot()["age"])
        dev.poll()
        self.assertTrue(dev.snapshot()["live"])
        self.clock.now = 11
        calls = len(self.boards.calls)
        dev.poll()
        self.assertEqual(len(self.boards.calls), calls)
        self.assertFalse(dev.snapshot()["live"])
        self.boards.t_ms += 11000
        dev.poll()
        self.assertTrue(dev.snapshot()["live"])

    def test_stale_and_repeated_sample(self):
        dev = self.device(continuous=True)
        dev.poll()
        before = dev.snapshot()
        self.assertTrue(before["live"])
        self.clock.now = 1
        dev.poll()
        self.assertEqual(dev.snapshot()["age"], 1)
        self.clock.now = 5
        stale = dev.snapshot()
        self.assertFalse(stale["live"])
        self.assertEqual(stale["status"], {})
        dev.poll()
        self.assertFalse(dev.snapshot()["live"])
        self.assertEqual(dev.snapshot()["error"], "timeout")
        self.boards.t_ms += 5000
        dev.poll()
        self.assertGreater(dev.snapshot()["generation"], before["generation"])

    def test_reboot_disconnect_boot_and_recovery(self):
        dev = self.device(continuous=True)
        dev.poll()
        first = dev.snapshot()["generation"]
        self.boards.t_ms = 5
        dev.poll()
        second = dev.snapshot()["generation"]
        self.assertGreater(second, first)
        self.boards.roles["robot"] = "boot"
        dev.poll()
        self.assertFalse(dev.snapshot()["live"])
        dev.poll()
        boot = dev.snapshot()
        self.assertEqual(boot["status"]["role"], "boot")
        self.assertNotIn("angle", boot["status"])
        self.assertGreater(boot["generation"], second)
        self.boards.roles["robot"] = "app"
        dev.poll()
        self.assertGreater(dev.snapshot()["generation"], boot["generation"])

    def test_wrong_device(self):
        dev = self.device("camera", continuous=True,
                          request=Mock(return_value={"role": "app", "robot_ready": True}))
        dev.poll()
        self.assertFalse(dev.snapshot()["live"])
        self.assertEqual(dev.snapshot()["error"], "identity_mismatch")

    def test_camera_uptime_and_reconnect(self):
        dev = self.device("camera", continuous=True)
        dev.poll()
        self.assertTrue(dev.snapshot()["live"])
        self.clock.now = 15
        dev.poll()
        self.assertFalse(dev.snapshot()["live"])
        self.boards.t_ms = 10
        dev.poll()
        self.assertTrue(dev.snapshot()["live"])
        self.assertEqual(dev.snapshot()["generation"], 1)
        self.boards.t_ms = 2
        dev.poll()
        self.assertEqual(dev.snapshot()["generation"], 2)

    def test_reset_or_close_discards_inflight_result(self):
        for action in ("reset", "close"):
            def change(*args, **kwargs):
                if action == "reset":
                    dev.reset("192.168.1.5")
                else:
                    dev.close()
                return self.boards(*args, **kwargs)
            dev = self.device(continuous=True, request=change)
            self.boards.calls.clear()
            dev.poll()
            self.assertFalse(dev.snapshot()["live"])
            self.assertEqual(len(self.boards.calls), 1)

    def test_bad_payload_and_no_old_telemetry_at_initialization(self):
        for bad in ([], {"role": "app", "angle": float("nan"), "t_ms": 20},
                    {"role": "app", "t_ms": "abc"}, {}):
            request = Mock(side_effect=[{"role": "app", "robot_ready": True}, bad])
            dev = self.device(continuous=True, request=request)
            dev.poll()
            self.assertFalse(dev.snapshot()["live"])
        request = Mock(side_effect=[{"role": "app", "robot_ready": True},
                                    {"role": "app", "t_ms": 25, "angle": 4},
                                    {"ok": False, "error": "robot not ready"},
                                    {"role": "app", "robot_ready": False}])
        dev = self.device(continuous=True, request=request)
        dev.poll()
        dev.poll()
        self.assertNotIn("angle", dev.snapshot()["status"])
        self.assertFalse(dev.snapshot()["status"]["robot_ready"])

    def test_slow_response_never_appears_fresh(self):
        def slow(*args, **kwargs):
            self.clock.now += 16
            return self.boards(*args, **kwargs)
        dev = self.device("camera", continuous=True, request=slow)
        dev.poll()
        self.assertEqual(dev.snapshot()["error"], "timeout")
        self.assertFalse(dev.snapshot()["live"])

    def test_partial_telemetry_does_not_inherit_missing_values(self):
        request = Mock(side_effect=[{"role": "app", "robot_ready": True, "build": "A"},
                                    {"role": "app", "t_ms": 1, "angle": 4, "speed": 2},
                                    {"role": "app", "t_ms": 2, "angle": 5}])
        dev = self.device(continuous=True, request=request)
        dev.poll()
        dev.poll()
        state = dev.snapshot()["status"]
        self.assertNotIn("speed", state)
        self.assertEqual(state["build"], "A")


class ServiceTests(unittest.TestCase):
    def setUp(self):
        self.clock = Clock()
        self.boards = Boards()

    def runtime(self, transport=None):
        factory = partial(Device, request=transport or self.boards)
        return Runtime("192.168.1.2", "192.168.1.3", clock=self.clock, device_factory=factory)

    def serve(self, port=0):
        self.rt = self.runtime()
        self.server = Service(self.rt, port=port)
        self.thread = threading.Thread(target=self.server.serve_forever, args=(.02,), daemon=True)
        self.thread.start()
        self.addCleanup(self.stop)
        self.port = self.server.server_port
        self.assertEqual(self.server.server_address[0], "127.0.0.1")

    def stop(self):
        if self.thread.is_alive():
            self.server.shutdown()
            self.thread.join(1)
            self.server.server_close()
        self.assertFalse(self.thread.is_alive())
        self.assertFalse(any(t.is_alive() for t in self.rt.workers))

    def get(self, path, headers=None, method="GET"):
        if headers is None:
            headers = {"X-Wheel-Console": "1"}
        conn = http.client.HTTPConnection("127.0.0.1", self.port, timeout=2)
        try:
            conn.request(method, path, headers=headers)
            with conn.getresponse() as r:
                return r.status, json.loads(r.read())
        finally:
            conn.close()

    def test_loopback_and_read_only(self):
        self.serve()
        code, health = self.get("/v1/health")
        self.assertEqual(code, 200)
        self.assertEqual(health["version"], 1)
        self.assertEqual(health["instance_id"], self.get("/v1/state")[1]["instance_id"])
        for headers in ({}, {"X-Wheel-Console": "1", "Host": "invalid"},
                        {"X-Wheel-Console": "1", "Origin": "http://example.org"}):
            self.assertEqual(self.get("/v1/state", headers)[0], 403)
        for path in ("/", "/state", "/api/ota/enter", "/api/config", "/audio.pcm", "/stream.mjpg"):
            self.assertEqual(self.get(path)[0], 404)
        for path in ("/v1/state", "/stop", "/connect", "/play", "/config", "/api/ota/enter"):
            self.assertEqual(self.get(path, method="POST")[0], 405)
        for _, user, password, path in self.boards.calls:
            self.assertIsNone(user)
            self.assertIsNone(password)
            self.assertIn(path, ("/api/status", "/api/health", "/api/telemetry"))

    def test_zero_viewers_past_both_idle_limits(self):
        self.serve()
        wait_until(lambda: all(d.last is not None for d in self.rt.devices.values()))
        for now in (11, 132, 260):
            self.clock.now = now
            self.boards.t_ms = now * 1000
            start = len(self.boards.calls)
            for device in self.rt.devices.values():
                device.wake.set()
            # No client read or call to snapshot to maintain demand.
            wait_until(lambda: all(d.last == now for d in self.rt.devices.values()))
            addresses = {c[0] for c in self.boards.calls[start:]}
            self.assertEqual(addresses, {"192.168.1.2", "192.168.1.3:8081"})
        self.assertEqual(self.get("/v1/health")[1]["uptime_ms"], 260000)
        state = self.get("/v1/state")[1]
        self.assertEqual(state["robot"]["status"]["t_ms"], 260000)
        self.assertEqual(state["camera"]["age_ms"], 0)

    def test_independent_reconnect_and_boot(self):
        self.boards.roles = {"robot": None, "camera": None}
        self.serve()
        wait_until(lambda: len(self.boards.calls) >= 4)
        self.assertEqual(self.get("/v1/health")[0], 200)
        state = self.get("/v1/state")[1]
        for board in self.boards.roles:
            self.assertFalse(state[board]["live"])
            self.assertIsNone(state[board]["age_ms"])
            self.assertIsNone(state[board]["role"])
            self.assertEqual(state[board]["status"], {})
        for board in ("camera", "robot"):
            self.boards.roles[board] = "app"
            self.rt.devices[board].wake.set()
            wait_until(lambda: self.rt.state()[board]["live"])
        self.boards.roles["camera"] = "boot"
        self.rt.devices["camera"].wake.set()
        wait_until(lambda: self.rt.state()["camera"]["role"] == "boot")
        self.assertTrue(self.get("/v1/state")[1]["robot"]["live"])
        self.boards.roles["camera"] = None
        self.rt.devices["camera"].wake.set()
        wait_until(lambda: not self.rt.state()["camera"]["live"])
        self.assertEqual(self.rt.state()["camera"]["status"], {})
        self.assertEqual(self.rt.state()["robot"]["role"], "app")

    def test_second_listener_cannot_poll_and_port_is_reusable(self):
        self.serve()
        first = self.get("/v1/health")[1]["instance_id"]
        other_boards = Boards()
        second = self.runtime(other_boards)
        with self.assertRaises(OSError):
            Service(second, port=self.port)
        self.assertFalse(other_boards.calls)
        self.assertFalse(second.workers)
        self.stop()
        self.serve(self.port)
        self.assertNotEqual(self.get("/v1/health")[1]["instance_id"], first)

    def test_close_is_bounded_even_during_blocked_io(self):
        waiting, release = threading.Event(), threading.Event()

        def blocked(*args, **kwargs):
            waiting.set()
            release.wait(3)
            return self.boards(*args, **kwargs)
        rt = self.runtime(blocked)
        rt.start()
        try:
            self.assertTrue(waiting.wait(1))
            start = time.monotonic()
            self.assertTrue(rt.close(timeout=.05))
            self.assertLess(time.monotonic() - start, .8)
        finally:
            release.set()
            self.assertEqual(rt.close(timeout=1), [])
        self.assertFalse(rt.state()["robot"]["live"])
        self.assertFalse(rt.state()["camera"]["live"])
        self.assertNotIn("/api/telemetry", [call[-1] for call in self.boards.calls])
