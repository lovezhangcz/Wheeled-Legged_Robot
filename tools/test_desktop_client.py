"""Native desktop integration with simulated boards and in-memory JPEGs."""
import threading
import time
import unittest
from unittest.mock import patch

try:
    from PySide6.QtCore import QBuffer, QIODevice, Qt
    from PySide6.QtGui import QImage
    from PySide6.QtWidgets import QApplication
except ImportError:
    QApplication = None

from brain.client import Client
from brain.devices import Device
from tools.test_client import Session
from tools.test_service import Boards


def until(app, predicate, timeout=5):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        app.processEvents()
        if predicate():
            return
        time.sleep(.015)
    raise AssertionError("timed out waiting for desktop")


@unittest.skipUnless(QApplication, "run with desktop environment for native Qt coverage")
class DesktopTests(unittest.TestCase):
    def test_direct_mode_still_uses_devices(self):
        from brain.desktop import Dashboard
        app = QApplication.instance() or QApplication([])
        app.setQuitOnLastWindowClosed(False)
        boards = Boards()
        devices = [Device(name, "192.168.1.2", request=boards) for name in ("robot", "camera")]
        window = Dashboard(*devices)
        self.addCleanup(window.close)
        window.paused = True
        for dev in devices:
            dev.poll()
        window.refresh()
        self.assertTrue(window.connection.isEnabled())
        self.assertTrue(window.chart.active)
        self.assertTrue(window.bottom.isEnabled())
        window.close()
        self.assertTrue(all(dev.closed.is_set() for dev in devices))

    def test_share_switch_reconnect_and_close(self):
        from brain.desktop import Dashboard
        from brain.motion import MotionWindow
        app = QApplication.instance() or QApplication([])
        app.setQuitOnLastWindowClosed(False)
        opened = []
        stalled = threading.Event()

        def video(addr, settings, cancel, publish):
            opened.append(settings)
            width = int(settings[0])
            image = QImage(width, width*3//4, QImage.Format_RGB32)
            image.fill(Qt.blue)
            buf = QBuffer()
            buf.open(QIODevice.WriteOnly)
            if not image.save(buf, "JPEG"):
                raise ValueError("JPEG support unavailable")
            data = bytes(buf.data())
            while not cancel.wait(.04):
                if not stalled.is_set():
                    publish(data, "")

        session = Session(video)
        self.addCleanup(session.close)
        windows = []
        for _ in range(2):
            client = Client(session.port)
            client.start()
            window = Dashboard(*client.boards, client=client)
            window.setAttribute(Qt.WA_DontShowOnScreen)
            window.show()
            windows.append(window)
            self.addCleanup(window.close)
            until(app, lambda: window.jpeg and window.chart.active)

        a, b = windows
        until(app, lambda: not a.size_box.isEnabled() and not b.size_box.isEnabled())
        self.assertEqual(opened, [("320", True, "22")])
        self.assertFalse(a.listen.isEnabled())
        self.assertFalse(a.connection.isEnabled())
        with patch("brain.motion.tuning.read_config") as read, patch("brain.motion.tuning.apply_config") as write:
            a.motion = MotionWindow(a)
            a.motion.setAttribute(Qt.WA_DontShowOnScreen)
            a.open_motion()
            a.motion.reload()
            a.motion.submit(True)
            self.assertFalse(a.motion.trial.isEnabled())
            self.assertFalse(a.motion.reload_btn.isEnabled())
            read.assert_not_called()
            write.assert_not_called()
        a.pause.click()
        until(app, lambda: b.size_box.isEnabled() and session.hub.info()["viewers"] == 1)
        self.assertIsNone(a.jpeg)
        b.size_box.setCurrentIndex(0)
        until(app, lambda: b.jpeg and b.preview.image.width() == 160)
        a.pause.click()
        until(app, lambda: a.jpeg and a.size_box.currentIndex() == 0)
        self.assertEqual(a.preview.image.width(), 160)
        stalled.set()
        until(app, lambda: not a.jpeg and not b.jpeg)
        self.assertFalse(a.shot.isEnabled())
        self.assertIsNone(b.preview.image)
        self.assertEqual(session.hub.info()["viewers"], 2)
        stalled.clear()
        until(app, lambda: a.jpeg and b.jpeg)
        first_instance = a.previous["camera"]
        session.close()
        until(app, lambda: not a.jpeg and not a.chart.rows and not b.jpeg and not b.chart.rows)
        self.assertFalse(a.motion.samples)
        restart = Session(video, session.port)
        self.addCleanup(restart.close)
        until(app, lambda: a.jpeg and b.jpeg and a.chart.active and b.chart.active)
        self.assertNotEqual(first_instance, a.previous["camera"])
        a.close()
        until(app, lambda: restart.hub.info()["viewers"] == 1)
        self.assertTrue(b.jpeg)
        b.close()
        until(app, lambda: restart.hub.worker is None)
        self.assertTrue(all(t.is_alive() for t in restart.runtime.workers))
        self.assertFalse(any(w.client.worker.is_alive() for w in windows))
