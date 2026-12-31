"""Read-only loopback client for RobotBrain. No device addresses are contacted."""
import http.client
import json
import socket
import threading
import time
from urllib.parse import urlencode

from .media import frames

HEADERS = {"X-Wheel-Console": "1"}


def validate_state(data):
    if (not isinstance(data, dict) or type(data.get("version")) is not int or data["version"] != 1
            or not isinstance(data.get("instance_id"), str) or not data["instance_id"]):
        raise ValueError("服务协议不兼容")
    video = data.get("video", {})
    if not isinstance(video, dict) or type(video.get("viewers", 0)) is not int or video.get("viewers", 0) < 0:
        raise ValueError("视频状态无效")
    for board in ("robot", "camera"):
        item = data.get(board)
        if not isinstance(item, dict) or item.get("board") != board:
            raise ValueError("服务设备不符")
        generation, age = item.get("generation"), item.get("age_ms")
        if (type(generation) is not int or generation < 0 or type(item.get("live")) is not bool
                or not isinstance(item.get("status"), dict)
                or (age is not None and (type(age) is not int or age < 0))):
            raise ValueError("设备状态格式无效")
        if item["live"] and (age is None or item.get("role") not in ("app", "boot")
                             or item["role"] != item["status"].get("role")):
            raise ValueError("设备角色无效")


class RemoteBoard:
    """Snapshot adapter for the desktop. Deliberately has no write or device API."""
    def __init__(self, client, board):
        self.client, self.board = client, board

    def snapshot(self):
        return self.client.snapshots()[self.board]

    @property
    def generation(self):
        return self.snapshot()["generation"]


class Client:
    def __init__(self, port=8765, clock=time.monotonic):
        self.port, self.clock = port, clock
        self.lock = threading.Lock()
        self.closed = threading.Event()
        self.state = None
        self.received = 0
        self.epoch = 0
        self.message = "正在连接 RobotBrain"
        self.socket = None
        self.boards = [RemoteBoard(self, name) for name in ("robot", "camera")]
        self.worker = threading.Thread(target=self.run, name="robotbrain-client", daemon=True)

    def start(self):
        self.worker.start()

    def run(self):
        while not self.closed.is_set():
            try:
                self.poll()
            except (OSError, http.client.HTTPException, ValueError, RecursionError):
                with self.lock:
                    if self.state is not None:
                        self.epoch += 1
                    self.state = None
                    self.message = "RobotBrain 未连接，正在重试"
            self.closed.wait(.25)

    def poll(self):
        conn = http.client.HTTPConnection("127.0.0.1", self.port, timeout=1)
        try:
            conn.request("GET", "/v1/state", headers=HEADERS)
            with conn.getresponse() as r:
                if r.status != 200:
                    raise OSError("RobotBrain 状态不可用")
                data = json.loads(r.read(65537))
        finally:
            conn.close()
        validate_state(data)
        with self.lock:
            if self.state is not None and self.state["instance_id"] == data["instance_id"]:
                for board in ("robot", "camera"):
                    if data[board]["generation"] < self.state[board]["generation"]:
                        raise ValueError("设备状态已过期")
            if self.closed.is_set():
                return
            self.state = data
            self.received = self.clock()
            self.message = ""

    def snapshots(self):
        with self.lock:
            elapsed = max(0, self.clock() - self.received)
            state = self.state if elapsed < 2 and not self.closed.is_set() else None
            result = {}
            for name, ttl in (("robot", 5), ("camera", 15)):
                item = state[name] if state else {}
                age = item.get("age_ms")
                age = None if age is None else age / 1000 + elapsed
                live = bool(item.get("live") and age is not None and age < ttl)
                key = (self.epoch, state["instance_id"], item["generation"]) if state else None
                result[name] = dict(live=live, status=item["status"] if live else {},
                                    addr=item.get("addr") if live else None, generation=key, age=age,
                                    message="" if live else self.message or item.get("error") or "状态超时")
            result["connected"] = state is not None
            result["viewers"] = state.get("video", {}).get("viewers", 0) if state else 0
            return result

    def video(self, key, settings, cancel, publish, selected):
        _, instance, generation = key
        query = urlencode(dict(width=settings[0], mode="stream" if settings[1] else "single", quality=settings[2]))
        headers = {**HEADERS, "X-Wheel-Instance": instance, "X-Wheel-Generation": str(generation)}
        conn = http.client.HTTPConnection("127.0.0.1", self.port, timeout=8)
        sock = None
        try:
            conn.connect()
            with self.lock:
                if cancel.is_set() or self.closed.is_set():
                    return
                self.socket = sock = conn.sock
            conn.request("GET", "/v1/stream.mjpg?" + query, headers=headers)
            with conn.getresponse() as r:
                if (r.status != 200 or r.getheader("X-Wheel-Instance") != instance
                        or r.getheader("X-Wheel-Generation") != str(generation)):
                    raise OSError("共享视频暂不可用")
                actual = json.loads(r.getheader("X-Wheel-Video", "null"))
                if (not isinstance(actual, list) or len(actual) != 3 or type(actual[1]) is not bool
                        or actual[0] not in ("160", "320", "640", "800") or actual[2] not in ("12", "22", "34")):
                    raise ValueError("共享视频档位无效")
                selected(actual)
                start, count, size, stats = self.clock(), 0, 0, ""
                for data in frames(r):
                    snap = self.snapshots()["camera"]
                    if cancel.is_set() or self.closed.is_set() or not snap["live"] or snap["generation"] != key:
                        return
                    count += 1
                    size += len(data)
                    elapsed = self.clock() - start
                    if elapsed >= 1:
                        stats = f"{count/elapsed:.1f} fps   ·   {size/elapsed/1000:.0f} kB/s"
                        start, count, size = self.clock(), 0, 0
                    publish(data, stats)
        finally:
            conn.close()
            with self.lock:
                if self.socket is sock:
                    self.socket = None

    def stop_video(self):
        with self.lock:
            sock, self.socket = self.socket, None
        if sock:
            try:
                sock.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass

    def close(self):
        self.closed.set()
        self.stop_video()
        if self.worker.is_alive():
            self.worker.join(1.2)
