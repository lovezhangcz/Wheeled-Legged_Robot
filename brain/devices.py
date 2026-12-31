"""Shared LAN clients and speech processing for WheelRobot."""
import array
import base64
import ipaddress
import json
from pathlib import Path
import shutil
import socket
import subprocess
import threading
import time
import urllib.request

from tools.ota_image import endpoint, check_board
from tools.robot_loop import api, OPENER, DEFAULT_USER, DEFAULT_PASS, RobotError


def open_media(addr, path):
    auth = base64.b64encode(f"{DEFAULT_USER}:{DEFAULT_PASS}".encode()).decode()
    request = urllib.request.Request(f"http://{addr}{path}", headers={"Authorization": "Basic " + auth})
    return OPENER.open(request, timeout=8)


def parse_host(value):
    value = value.strip().lower()
    if value in ("wheelrobot.local", "wheelcam.local"):
        return value
    addr = ipaddress.IPv4Address(value)
    if not addr.is_private or addr.is_loopback or addr.is_unspecified or addr.is_reserved:
        raise ValueError("请输入局域网 IPv4 地址")
    return str(addr)


class Device:
    """One polling worker per board. Legacy dashboards activate it on demand."""

    MESSAGES = {"connecting": "正在连接", "timeout": "连接超时", "closed": "已关闭",
                "unavailable": "连接失败，正在重试", "identity_mismatch": "设备身份不符",
                "invalid_response": "设备响应无效"}

    def __init__(self, board, host, *, continuous=False, clock=time.monotonic,
                 request=api, resolve=socket.gethostbyname):
        self.board = board
        self.host = parse_host(host)
        self.continuous = continuous
        self.clock, self.request, self.resolve = clock, request, resolve
        self.ttl = 5 if board == "robot" else 15
        self.lock = threading.Lock()
        self.wake = threading.Event()
        self.closed = threading.Event()
        self.generation = 0
        self.state = {}
        self.board_status = {}
        self.addr = self.last = self.demand = None
        self.error = "connecting"
        self.last_sample = None
        self.checked = None
        self.failures = 0

    def _disconnect(self, reason):
        if self.addr:
            self.generation += 1
        self.addr = self.checked = None
        self.state = {}
        self.board_status = {}
        self.error = reason

    def reset(self, host):
        host = parse_host(host)
        with self.lock:
            self.host = host
            if not self.addr:
                self.generation += 1
            self._disconnect("connecting")
            self.last = self.last_sample = None
            self.failures = 0
            self.wake.set()

    def snapshot(self):
        with self.lock:
            now = self.clock()
            if not self.continuous:
                if self.demand is None or now - self.demand > 10:
                    self.wake.set()
                self.demand = now
            age = None if self.last is None else now - self.last
            live = bool(self.addr and age is not None and age < self.ttl)
            error = None if live else self.error or "timeout"
            return dict(host=self.host, addr=self.addr, live=live, status=self.state if live else {},
                        generation=self.generation, age=age, error=error,
                        message=self.MESSAGES.get(error, ""))

    def app(self):
        device = self.snapshot()
        if not device["live"] or device["status"].get("role") != "app":
            raise RuntimeError("设备应用尚未连接")
        return device["addr"]

    def close(self):
        with self.lock:
            self.closed.set()
            self._disconnect("closed")
            self.wake.set()

    def run(self):
        while not self.closed.is_set():
            self.wake.clear()
            delay = self.poll()
            self.wake.wait(delay)

    def _read(self, addr, path, generation, timeout):
        if self.closed.is_set() or self.generation != generation:
            raise InterruptedError()
        data = self.request(addr, None, None, path, timeout=timeout)
        if not isinstance(data, dict):
            raise ValueError("invalid response")
        # Reject non-finite numbers before they can break JSON for both devices.
        json.dumps(data, ensure_ascii=False, allow_nan=False).encode()
        return data

    def _status(self, addr, gen):
        try:
            state = self._read(addr, "/api/status", gen, 3)
        except RobotError:
            # BOOT protects /api/status. Its public identity endpoint needs no password.
            state = self._read(addr, "/api/health", gen, 2)
            if state.get("role") != "boot" or state.get("ok") is not True:
                raise ValueError("invalid health")
        check_board(state, self.board)
        if state.get("role") not in ("app", "boot"):
            raise RuntimeError("unknown device role")
        if state["role"] == "app" and type(state.get(self.board + "_ready")) is not bool:
            raise RuntimeError("missing application identity")
        return state

    def _sample(self, addr, gen, status, previous, checked):
        sample = self._read(addr, "/api/telemetry", gen, 2)
        if sample.get("ok") is False and sample.get("error") == "robot not ready":
            # Never carry sensor fields over from an earlier ready state.
            if status["robot_ready"]:
                status = self._status(addr, gen)
            if status["role"] == "app":
                status = {**status, "robot_ready": False, "balancing": False}
            return status, status, None, 1
        check_board(sample, self.board)
        if sample.get("role") != "app" or type(sample.get("t_ms")) is not int:
            raise ValueError("invalid telemetry")
        if sample["t_ms"] < previous.get("t_ms", 0):
            status = self._status(addr, gen)
            if status["role"] != "app":
                raise ValueError("role changed during poll")
            checked = self.clock()
        state = {**status, **sample, "robot_ready": True, "uptime_ms": sample["t_ms"]}
        return state, status, checked, .2

    def poll(self):
        """One cycle, returning the delay until the next. Never hold the lock during I/O."""
        with self.lock:
            now = self.clock()
            if self.closed.is_set():
                return 0
            if not self.continuous and (self.demand is None or now - self.demand > 10):
                return .5
            if self.last is not None and now - self.last >= self.ttl and self.addr:
                self._disconnect("timeout")
            gen, host, addr = self.generation, self.host, self.addr
            previous, status, checked = self.state, self.board_status, self.checked

        robot = self.board == "robot"
        interval = 4
        try:
            if not addr:
                addr = endpoint(parse_host(self.resolve(host)), self.board)
            if not robot or checked is None or now - checked >= 12:
                status = self._status(addr, gen)
                checked = self.clock() if status["role"] == "app" else None
            state = status
            if state["role"] == "boot":
                interval = 2
            elif robot:
                state, status, checked, interval = self._sample(addr, gen, status, previous, checked)
            uptime = state.get("uptime_ms")
            if uptime is not None and (type(uptime) is not int or uptime < 0):
                raise ValueError("invalid uptime")
        except (OSError, ValueError, RobotError, RuntimeError, TypeError, RecursionError) as exc:
            reason = ("identity_mismatch" if isinstance(exc, RuntimeError) else
                      "unavailable" if isinstance(exc, (OSError, RobotError)) else "invalid_response")
            with self.lock:
                if gen == self.generation and not self.closed.is_set():
                    self.failures += 1
                    if self.continuous or not self.addr or self.failures >= 2 or reason != "unavailable":
                        self._disconnect(reason)
            return 2

        with self.lock:
            if self.closed.is_set() or gen != self.generation:
                return 0
            received = self.clock()
            if received - now >= self.ttl:
                self._disconnect("timeout")
                return 2
            changed = previous and any(previous.get(k) != state.get(k) for k in ("role", "boot_id", "sha256"))
            old_time = previous.get("uptime_ms")
            stamp = (state["role"], state.get("sha256"), state.get("boot_id"), uptime)
            if uptime is not None and stamp == self.last_sample:
                # Even an expired or disconnected source must produce a new sample.
                return interval
            if changed or (old_time is not None and uptime is not None and uptime < old_time):
                self.generation += 1
            self.last_sample = stamp
            self.board_status = status
            self.addr, self.state, self.checked = addr, state, checked
            self.last, self.error, self.failures = received, None, 0
        return interval


def media_path(path, params):
    if path == "/audio.pcm":
        side = params.get("slot", ["left"])[0]
        if side not in ("left", "right"):
            raise ValueError("声道无效")
        return path + "?slot=" + side
    width = params.get("width", ["320"])[0]
    quality = params.get("quality", ["22"])[0]
    if path not in ("/stream.mjpg", "/capture.jpg") or width not in ("160", "320", "640", "800") or quality not in ("12", "22", "34"):
        raise ValueError("视频参数无效")
    return f"{path}?width={width}&quality={quality}"


def speech(text):
    """Use a fixed script, passing plain text on stdin. Never put user text in shell code."""
    if not text.strip() or len(text) > 160:
        raise ValueError("请输入 1 至 160 个字")
    shell = shutil.which("pwsh") or shutil.which("powershell")
    if not shell:
        raise RuntimeError("未找到 Windows 语音组件")
    result = subprocess.run([shell, "-NoProfile", "-NonInteractive", "-File", str(Path(__file__).with_name("speak.ps1"))],
                            input=base64.b64encode(text.encode()), capture_output=True, timeout=20,
                            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
    if result.returncode or not result.stdout:
        raise RuntimeError("语音合成失败，请检查 Windows 中文语音包")
    return base64.b64decode(result.stdout.strip(), validate=True)


def pcm_parts(data):
    """Split 16 kHz S16LE on short quiet regions near the camera's five-second limit."""
    samples = array.array("h", data)
    while len(samples) > 80000:
        cut = min(range(48000, 80001, 320), key=lambda i: (max(map(abs, samples[i-320:i])), -i))
        yield samples[:cut].tobytes()
        del samples[:cut]
    if samples:
        yield samples.tobytes()
