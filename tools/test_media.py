import io
import threading
import unittest
from unittest.mock import patch

from brain import media


class MediaTests(unittest.TestCase):
    def test_multipart(self):
        part = b"\r\n--wheelcam\r\nContent-Type: image/jpeg\r\nContent-Length: 4\r\n\r\n"
        stream = media.frames(io.BytesIO(part+b"1234"+part+b"abcd"+part+b"0"))
        self.assertEqual(next(stream), b"1234")
        self.assertEqual(next(stream), b"abcd")
        with self.assertRaises(OSError):
            next(stream)

    def test_oversized_frame(self):
        with self.assertRaises(ValueError):
            next(media.frames(io.BytesIO(b"--wheelcam\r\nContent-Length: 600000\r\n\r\n")))

    def test_tone(self):
        self.assertEqual(media.render("tone", "", 0), bytes(9600))
        self.assertNotEqual(media.render("tone", "", 50), bytes(9600))

    @patch("brain.media.api")
    @patch("brain.media.speech", return_value=bytes(180000))
    def test_cancel_stops_sending(self, speech, api):
        cancel = threading.Event()
        api.side_effect = lambda *a, **k: cancel.set()
        media.play("camera", "speech", "test", 50, cancel, lambda _: None)
        api.assert_called_once()
        self.assertLessEqual(len(api.call_args.kwargs["raw"]), 160000)
