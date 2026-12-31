"""RobotBrain read-only status service. Start with python -m brain.service."""
import argparse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
import select
import socket
import sys
from urllib.parse import parse_qs, urlsplit

from .devices import media_path
from .runtime import Runtime
from .video import VideoOffline


class ReadOnlyHandler(BaseHTTPRequestHandler):
    timeout = 3

    def log_message(self, *_):
        pass

    def reply(self, status, data):
        body = json.dumps(data, ensure_ascii=False, allow_nan=False).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        host = f"127.0.0.1:{self.server.server_port}"
        if (self.headers.get("Host") != host
                or self.headers.get("Origin", "http://" + host) != "http://" + host
                or self.headers.get("X-Wheel-Console") != "1"):
            return self.reply(403, {"error": "forbidden"})
        if self.path == "/v1/health":
            return self.reply(200, self.server.runtime.health())
        if self.path == "/v1/state":
            return self.reply(200, self.server.runtime.state())
        if self.path.partition("?")[0] == "/v1/stream.mjpg":
            return self.preview()
        self.reply(404, {"error": "not_found"})

    def preview(self):
        runtime = self.server.runtime
        if self.headers.get("X-Wheel-Instance") != runtime.instance_id:
            return self.reply(409, {"error": "instance_changed"})
        try:
            generation = int(self.headers.get("X-Wheel-Generation", ""))
            params = parse_qs(urlsplit(self.path).query, strict_parsing=True, keep_blank_values=True,
                              max_num_fields=3)
            if any(k not in ("width", "quality", "mode") or len(v) != 1 for k, v in params.items()):
                raise ValueError()
            media_path("/stream.mjpg", params)
            width = params.get("width", ["320"])[0]
            quality = params.get("quality", ["22"])[0]
            mode = params.get("mode", ["stream"])[0]
            if mode not in ("stream", "single"):
                raise ValueError()
        except ValueError:
            return self.reply(400, {"error": "invalid_video_settings"})

        def disconnected():
            return bool(select.select([self.connection], [], [], 0)[0])

        started = False
        try:
            with runtime.video.subscribe(generation, (width, mode == "stream", quality)) as (token, settings):
                last = None
                while True:
                    last = runtime.video.next_frame(token, last, disconnected)
                    if not started:
                        self.send_response(200)
                        self.send_header("Content-Type", "multipart/x-mixed-replace; boundary=wheelcam")
                        self.send_header("Cache-Control", "no-store")
                        self.send_header("X-Wheel-Instance", runtime.instance_id)
                        self.send_header("X-Wheel-Generation", str(generation))
                        self.send_header("X-Wheel-Video", json.dumps(settings))
                        self.end_headers()
                        started = True
                    data = last[0]
                    self.wfile.write(b"--wheelcam\r\nContent-Type: image/jpeg\r\nContent-Length: %d\r\n\r\n" % len(data))
                    self.wfile.write(data)
                    self.wfile.write(b"\r\n")
        except (VideoOffline, RuntimeError):
            if not started and not disconnected():
                return self.reply(503, {"error": "video_unavailable"})
        except OSError:
            pass

    def do_POST(self):
        self.reply(405, {"error": "read_only"})


class Service(ThreadingHTTPServer):
    # Prevent a second bind on Windows, even by a legacy HTTPServer using SO_REUSEADDR.
    allow_reuse_address = os.name != "nt"

    def server_bind(self):
        if os.name == "nt":
            self.socket.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
        super().server_bind()

    def __init__(self, runtime, *, port=8765):
        self.runtime = runtime
        super().__init__(("127.0.0.1", port), ReadOnlyHandler)
        try:
            runtime.start()
        except BaseException:
            self.server_close()
            raise

    def server_close(self):
        super().server_close()
        pending = self.runtime.close()
        if pending:
            print("退出时仍在等待网络调用 " + ", ".join(pending), file=sys.stderr)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--robot", default=os.environ.get("ROBOT_HOST", "wheelrobot.local"))
    parser.add_argument("--camera", default=os.environ.get("CAMERA_HOST", "wheelcam.local"))
    args = parser.parse_args()
    try:
        runtime = Runtime(args.robot, args.camera)
    except ValueError as exc:
        parser.error(str(exc))
    try:
        server = Service(runtime)
    except OSError as exc:
        parser.error(f"无法监听 127.0.0.1:8765，请检查是否已启动 RobotBrain 或备用网页。{exc}")
    with server:
        print("RobotBrain  http://127.0.0.1:8765  只读状态服务，按 Ctrl+C 退出", flush=True)
        try:
            server.serve_forever(poll_interval=.2)
        except KeyboardInterrupt:
            pass


if __name__ == "__main__":
    main()
