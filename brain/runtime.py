"""Long-lived controller and camera polling, independent of any user interface."""
import threading
import time
import uuid

from .devices import Device
from .video import VideoHub


class Runtime:
    def __init__(self, robot, camera, *, clock=time.monotonic, device_factory=Device,
                 video_factory=VideoHub):
        self.clock = clock
        self.instance_id = uuid.uuid4().hex
        self.devices = {board: device_factory(board, host, continuous=True, clock=clock)
                        for board, host in (("robot", robot), ("camera", camera))}
        self.video = video_factory(self.devices["camera"])
        self.workers = []
        self.started = None

    def start(self):
        if self.started is not None:
            raise RuntimeError("RobotBrain is already running")
        self.started = self.clock()
        for board, device in self.devices.items():
            thread = threading.Thread(target=device.run, name="poll-" + board, daemon=True)
            thread.start()
            self.workers.append(thread)

    def close(self, timeout=5):
        video = self.video.close()
        if video and video not in self.workers:
            self.workers.append(video)
        for device in self.devices.values():
            device.close()
        # A system DNS lookup may outlive socket timeouts. Never block process exit on it.
        deadline = time.monotonic() + timeout
        for thread in self.workers:
            thread.join(max(0, deadline - time.monotonic()))
        return [t.name for t in self.workers if t.is_alive()]

    def health(self):
        return dict(version=1, instance_id=self.instance_id,
                    uptime_ms=int((self.clock() - self.started) * 1000))

    def state(self):
        result = dict(version=1, instance_id=self.instance_id, video=self.video.info())
        for board, device in self.devices.items():
            snap = device.snapshot()
            age = snap["age"]
            result[board] = dict(board=board, role=snap["status"].get("role"), addr=snap["addr"],
                                 generation=snap["generation"], live=snap["live"],
                                 age_ms=None if age is None else int(age * 1000),
                                 status=snap["status"], error=snap["error"])
        return result
