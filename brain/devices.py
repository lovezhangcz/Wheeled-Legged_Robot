"""Shared LAN clients and speech processing for WheelRobot."""
import array
import base64
import ipaddress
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
    """Keep slow mDNS and offline devices out of the web and telemetry threads."""
    def __init__(self, board, host):
        self.board = board
        self.host = parse_host(host)
        self.lock = threading.Lock()
        self.wake = threading.Event()
        self.generation = 0
        self.state = {}
        self.addr = None
        self.last = 0
        self.error = "正在连接"
        self.demand = 0
        self.closed = threading.Event()

    def reset(self, host):
        with self.lock:
            self.host = parse_host(host)
            self.generation += 1
            self.addr = None
            self.state = {}
            self.last = 0
            self.error = "正在连接"
            self.wake.set()

    def snapshot(self):
        with self.lock:
            if not self.demand or time.monotonic() - self.demand > 10:
                self.wake.set()
            self.demand = time.monotonic()
            age = self.demand - self.last
            live = bool(self.addr and age < (5 if self.board == "robot" else 15))
            return dict(host=self.host, addr=self.addr, live=live, status=self.state if live else {},
                        age=round(age, 2) if self.last else None,
                        message="" if live else self.error or "连接超时")

    def app(self):
        device = self.snapshot()
        if not device["live"] or device["status"].get("role") != "app":
            raise RuntimeError("设备应用尚未连接")
        return device["addr"]

    def close(self):
        self.closed.set()
        self.wake.set()

    def run(self):
        checked = 0
        failures = 0
        while not self.closed.is_set():
            self.wake.clear()
            with self.lock:
                gen, host, addr, state = self.generation, self.host, self.addr, self.state
            if time.monotonic() - self.demand > 10:
                self.wake.wait(.5)
                continue
            robot = self.board == "robot"
            interval = .2 if robot else 4
            try:
                if not addr or time.monotonic() - checked > (12 if robot else 3):
                    if not addr:
                        addr = endpoint(parse_host(socket.gethostbyname(host)), self.board)
                    try:
                        state = api(addr, None, None, "/api/status", timeout=3)
                    except RobotError:
                        state = api(addr, None, None, "/api/health", timeout=2)
                    check_board(state, self.board)
                    if state.get("role") not in ("app", "boot"):
                        raise ValueError("设备角色不符")
                    if robot and state["role"] == "app" and "robot_ready" not in state:
                        raise ValueError("主板身份不符")
                    checked = time.monotonic()
                if robot and state["role"] == "app":
                    sample = api(addr, None, None, "/api/telemetry", timeout=2)
                    if "t_ms" in sample:
                        state = {**state, **sample, "robot_ready": True, "uptime_ms": sample["t_ms"]}
                    else:
                        state = {**state, "robot_ready": False, "balancing": False}
                        state.pop("t_ms", None)
                        interval = 1
                elif state["role"] == "boot":
                    interval, checked = 2, 0
                with self.lock:
                    if self.generation == gen:
                        self.addr, self.state = addr, state
                        self.last, self.error = time.monotonic(), ""
                failures = 0
            except (OSError, ValueError, RobotError, RuntimeError, TypeError, AttributeError) as exc:
                failures += 1
                with self.lock:
                    if self.generation == gen and (not self.addr or failures >= 2 or isinstance(exc, (ValueError, RuntimeError))):
                        self.addr = None
                        self.error = "设备身份不符" if isinstance(exc, (ValueError, RuntimeError)) else "连接失败，正在重试"
                interval = 2
            self.wake.wait(interval)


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
