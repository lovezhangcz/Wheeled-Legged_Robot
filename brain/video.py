"""Single camera producer. A subscriber keeps a cursor, never a queue of frames."""
from contextlib import contextmanager
import http.client
import threading
import time

from . import media


class VideoOffline(Exception):
    pass


class VideoHub:
    def __init__(self, camera, source=media.video):
        self.camera = camera
        self.source = source
        self.changed = threading.Condition()
        self.closed = False
        self.worker = None
        self.users = 0
        self.latest = None
        self.settings = None
        self.generation = None
        self.cancel = None

    def info(self):
        with self.changed:
            return dict(viewers=self.users, settings=self.settings if self.users else None)

    def camera_address(self, generation):
        snap = self.camera.snapshot()
        if (snap["live"] and snap["generation"] == generation
                and snap["status"].get("role") == "app" and snap["status"].get("camera_ready")):
            return snap["addr"]
        return None

    @contextmanager
    def subscribe(self, generation, settings):
        with self.changed:
            addr = self.camera_address(generation)
            if self.closed or not addr:
                raise VideoOffline()
            if self.worker and (self.cancel.is_set() or self.generation != generation):
                raise VideoOffline()
            if not self.worker:
                self.settings, self.generation = settings, generation
                self.cancel = threading.Event()
                self.worker = threading.Thread(target=self._produce, args=(addr, self.cancel),
                                               name="camera-video", daemon=True)
                self.worker.start()
            self.users += 1
            token = self.cancel
            selected = self.settings
        try:
            yield token, selected
        finally:
            with self.changed:
                if self.cancel is token:
                    self.users -= 1
                    if not self.users:
                        token.set()
                        self.latest = None
                        self.changed.notify_all()

    def _produce(self, addr, token):
        def publish(data, stats):
            if not data.startswith(b"\xff\xd8") or not data.endswith(b"\xff\xd9"):
                raise ValueError("JPEG 帧不完整")
            with self.changed:
                if not self.camera_address(self.generation):
                    token.set()
                if not token.is_set():
                    self.latest = (data, time.monotonic())
                self.changed.notify_all()

        try:
            self.source(addr, self.settings, token, publish)
        except (OSError, ValueError, RuntimeError, http.client.HTTPException):
            # Terminate all old cursors. Clients can retry using their latest state.
            pass
        finally:
            with self.changed:
                token.set()
                # Retire this token before old subscribers run their cleanup.
                self.worker = self.latest = self.cancel = None
                self.users = 0
                self.changed.notify_all()

    def next_frame(self, token, previous, disconnected):
        deadline = time.monotonic() + 6
        while not disconnected():
            with self.changed:
                if token.is_set() or not self.camera_address(self.generation):
                    raise VideoOffline()
                now = time.monotonic()
                if now >= deadline:
                    raise VideoOffline()
                if self.latest is not None and self.latest is not previous and now - self.latest[1] < 2:
                    return self.latest
                self.changed.wait(.2)
        raise VideoOffline()

    def close(self):
        with self.changed:
            self.closed = True
            if self.cancel:
                self.cancel.set()
            self.latest = None
            self.changed.notify_all()
            return self.worker
