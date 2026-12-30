"""WheelRobot LAN console. Run from the repository with python -m brain.console."""
import argparse
import base64
import http.client
import json
import os
from pathlib import Path
import subprocess
import threading
import time
import urllib.error
import webbrowser
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlsplit

from tools.ota_image import PORTS
from tools.robot_loop import api, OPENER, DEFAULT_USER, DEFAULT_PASS, RobotError

from .devices import Device, media_path, open_media, parse_host, pcm_parts, speech

WEB = Path(__file__).with_name("web")
STATIC = {"/": ("index.html", "text/html; charset=utf-8"), "/app.js": ("app.js", "text/javascript"),
          "/app.css": ("app.css", "text/css"), "/icons.svg": ("icons.svg", "image/svg+xml")}


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def reply(self, body, code=200, mime="application/json; charset=utf-8"):
        if not isinstance(body, bytes):
            body = json.dumps(body, ensure_ascii=False, allow_nan=False).encode()
        self.send_response(code)
        self.send_header("Content-Type", mime)
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Frame-Options", "DENY")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def forward(self, path, query):
        cam = self.server.devices["camera"]
        addr = cam.app()
        dest = media_path(path, parse_qs(query))
        with open_media(addr, dest) as resp:
            self.send_response(200)
            self.send_header("Content-Type", resp.headers["Content-Type"])
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            try:
                while True:
                    data = resp.read1(32768)
                    if not data:
                        break
                    self.wfile.write(data)
            except (OSError, http.client.HTTPException):
                pass

    def dispatch(self):
        host = f"127.0.0.1:{self.server.server_port}"
        if self.headers.get("Host") != host or self.headers.get("Origin", "http://" + host) != "http://" + host:
            return self.reply({}, 403)
        url = urlsplit(self.path)
        path, devices = url.path, self.server.devices
        if self.command == "GET" and path in STATIC:
            name, mime = STATIC[path]
            return self.reply((WEB / name).read_bytes(), mime=mime)
        if self.headers.get("X-Wheel-Console") != "1":
            return self.reply({}, 403)
        if self.command == "GET":
            if path == "/state":
                self.server.last_view = time.monotonic()
                return self.reply({k: v.snapshot() for k, v in devices.items()})
            if path == "/config":
                return self.reply(api(devices["robot"].app(), None, None, "/api/config", timeout=4))
            if path in ("/capture.jpg", "/stream.mjpg", "/audio.pcm"):
                return self.forward(path, url.query)
        else:
            length = int(self.headers.get("Content-Length", "0"))
            if not 0 <= length <= 160000:
                raise ValueError("音频超过 5 秒")
            data = self.rfile.read(length)
            if len(data) != length:
                raise ValueError("数据不完整")
            if path == "/connect":
                names = json.loads(data)
                hosts = {k: parse_host(names[k]) for k in devices}
                for k, dev in devices.items():
                    dev.reset(hosts[k])
                return self.reply({"ok": True})
            if path == "/speech":
                return self.reply([base64.b64encode(part).decode() for part in pcm_parts(speech(data.decode()))])
            if path in ("/play", "/stop"):
                if path == "/play" and (not data or len(data) % 2):
                    raise ValueError("无效音频")
                addr = devices["camera"].app()
                return self.reply(api(addr, DEFAULT_USER, DEFAULT_PASS, "/api/audio" + path,
                                      method="POST", raw=data if path == "/play" else b"", timeout=20))
        self.reply({}, 404)

    def handle_request(self):
        try:
            self.dispatch()
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
            pass
        except urllib.error.HTTPError as exc:
            exc.close()
            self.reply({"error": {401: "请检查摄像头密码", 409: "通道被占用，请关闭其他预览或监听"}.get(exc.code, "设备拒绝请求")}, exc.code)
        except (ValueError, KeyError, TypeError, AttributeError) as exc:
            self.reply({"error": str(exc)}, 400)
        except (OSError, RuntimeError, RobotError, subprocess.SubprocessError, http.client.HTTPException) as exc:
            self.reply({"error": str(exc)}, 502)

    do_GET = do_POST = handle_request


class ConsoleServer(ThreadingHTTPServer):
    def __init__(self, port, devices):
        super().__init__(("127.0.0.1", port), Handler)
        self.devices = devices
        self.last_view = time.monotonic()
        self.timeout = 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--robot", default=os.environ.get("ROBOT_HOST", "wheelrobot.local"))
    parser.add_argument("--camera", default=os.environ.get("CAMERA_HOST", "wheelcam.local"))
    parser.add_argument("--port", type=int, default=8765)
    parser.add_argument("--no-browser", action="store_true")
    args = parser.parse_args()
    devices = {k: Device(k, getattr(args, k)) for k in PORTS}
    try:
        server = ConsoleServer(args.port, devices)
    except OSError:
        url = f"http://127.0.0.1:{args.port}/"
        if not args.no_browser:
            try:
                with OPENER.open(url, timeout=1) as page:
                    if b"<title>WheelRobot " in page.read(512):
                        webbrowser.open(url)
                        return
            except OSError:
                pass
        parser.error(f"无法监听 {url}，可通过 --port 指定其他端口")
    for dev in server.devices.values():
        threading.Thread(target=dev.run, daemon=True).start()
    url = f"http://127.0.0.1:{server.server_port}/"
    print("WheelRobot  " + url, flush=True)
    if not args.no_browser:
        webbrowser.open(url)
    try:
        while args.no_browser or time.monotonic() - server.last_view < 120:
            server.handle_request()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()


if __name__ == "__main__":
    main()
