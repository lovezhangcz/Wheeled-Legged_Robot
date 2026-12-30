"""Offline checks for motion tuning. All controller traffic is mocked."""
from copy import deepcopy
from threading import Event
import unittest
from unittest.mock import Mock, patch

from brain import tuning


def config():
    result = {k: 1 for k in tuning.SCALARS}
    result.update({k: [.2, .01, .2, .2, .1, .01, 1] for k in tuning.PID})
    return dict(result, deadzone=15, servo_l_init=90, servo_r_init=90,
                peek_angle_l=20, peek_angle_r=20, persist=False)


class TuningTests(unittest.TestCase):
    def setUp(self):
        self.base = config()
        self.target = deepcopy(self.base)
        self.target["low_p"][0] = .21
        self.device = Mock(generation=5)
        self.device.app.return_value = "192.168.1.2"
        self.identity = ("192.168.1.2", "image", 5)
        self.status = dict(sha256="image", role="app", robot_ready=True, balancing=False,
                           maintenance=False, monitor_mode=False, battery_flag=1)
        self.sample = dict(role="app", t_ms=500, angle=-44, speed=0, gyro=.1, yaw_gyro=-.2,
                           balancing=False, monitor_mode=False, battery_flag=1)
        self.cancel = Event()

    def send(self, persist=False):
        return tuning.apply_config(self.device, self.identity, self.base, self.target,
                                   persist, self.cancel)

    def test_bad_inputs(self):
        for key, value in (("low_p", [1]), ("high_d", [0]*7+[1]), ("joy_y_scale", 1.5),
                           ("deadzone", 2.5), ("rc1t0_high", 1.001), ("speed_low", float("nan")),
                           ("low_i", [0]*7), ("angle_zero_low", 11)):
            with self.subTest(key=key), self.assertRaises(ValueError):
                tuning.differences(self.base, {**self.target, key: value})

    @patch("brain.tuning.api")
    def test_trial_and_save(self, call):
        call.side_effect = [self.status, self.base, self.sample, {"ok": True, "persist": False}, self.target]
        self.assertEqual(self.send(), self.target)
        sent = call.call_args_list[3]
        self.assertEqual(sent.kwargs["method"], "POST")
        self.assertEqual(sent.kwargs["payload"], {"low_p": self.target["low_p"], "persist": False})
        self.assertEqual(sent.args[3], "/api/config")
        self.base = deepcopy(self.target)
        call.side_effect = [self.status, self.base, self.sample, {"ok": True, "persist": True}, self.target]
        self.assertEqual(self.send(True), self.target)
        self.assertEqual(call.call_args_list[-2].kwargs["payload"], {"persist": True})

    @patch("brain.tuning.api")
    def test_block_before_writing(self, call):
        for change in ({"balancing": True}, {"angle": 8}, {"battery_flag": 3},
                       {"speed": -3}, {"monitor_mode": True}, {"gyro": 12}):
            call.side_effect = [self.status, self.base, {**self.sample, **change}]
            with self.subTest(change=change), self.assertRaises(RuntimeError):
                self.send()
        for status, base in ((self.status, self.target), ({**self.status, "sha256":"new"}, self.base),
                             ({**self.status, "board":"camera"}, self.base)):
            call.side_effect = [status, base]
            with self.assertRaises(RuntimeError):
                self.send()
        self.cancel.set()
        call.side_effect = [self.status, self.base, self.sample]
        with self.assertRaises(RuntimeError):
            self.send()
        self.assertFalse(any(c.kwargs.get("method") == "POST" for c in call.call_args_list))

    @patch("brain.tuning.api")
    def test_readback_mismatch(self, call):
        call.side_effect = [self.status, self.base, self.sample, {"ok": True, "persist": False}, self.base]
        with self.assertRaisesRegex(RuntimeError, "回读"):
            self.send()
