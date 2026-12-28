"""BLE 配网、局域网上传和设备身份检查。"""
import json
import threading
import unittest
from http.server import BaseHTTPRequestHandler, HTTPServer
from unittest.mock import AsyncMock, patch

if __package__:
    from . import ble_loop, robot_loop
else:
    import ble_loop
    import robot_loop


class ProvisionTests(unittest.IsolatedAsyncioTestCase):
    async def test_utf8_and_limits(self):
        req = ble_loop.wifi_request('研发"部\\', '测试"1234')
        bot = ble_loop.BleRobot(None)
        raw = json.dumps(req, ensure_ascii=False).encode() + b"\n"
        for byte in raw:
            bot._on_notify(None, bytes([byte]))
        self.assertEqual(await bot.recv(0.1), req)
        for name, password in [("", ""), ("网" * 11, ""), ("a\0b", ""),
                               ("test", "bad"), ("test", "x" * 64)]:
            with self.assertRaises(ValueError):
                ble_loop.wifi_request(name, password)
        for password in ("", "a" * 64, "x" * 63):
            self.assertEqual(ble_loop.wifi_request("a" * 32, password)["pass"], password)

    async def test_old_network_is_not_provision_success(self):
        bot = AsyncMock()
        status = dict(ok=True, saved=True, connected=True, boot_id="123", ip="192.168.1.5")
        for result in ("connect_failed", "save_failed"):
            bot.cmd.return_value = dict(status, result=result)
            with self.assertRaises(RuntimeError):
                await ble_loop.wait_wifi(bot, configuring=True)
            self.assertEqual(await ble_loop.wait_wifi(bot), bot.cmd.return_value)
        bot.cmd.side_effect = [dict(status, result="connecting", connected=False),
                               dict(status, result="saved")]
        with patch.object(ble_loop.asyncio, "sleep", AsyncMock()):
            self.assertEqual((await ble_loop.wait_wifi(bot, True))["ip"], status["ip"])

    async def test_missing_config_or_bad_ip(self):
        bot = AsyncMock()
        for saved, ip in [(False, "0.0.0.0"), (True, "127.0.0.1"), (True, "0.0.0.0")]:
            bot.cmd.return_value = dict(ok=True, connected=True, saved=saved, ip=ip, boot_id="id")
            with self.assertRaises(RuntimeError):
                await ble_loop.wait_wifi(bot)


class HttpOnlyTests(unittest.TestCase):
    def test_wait_for_balance(self):
        with (patch.object(robot_loop, "api", side_effect=[
                dict(role="app", robot_ready=False, balancing=False),
                dict(role="app", robot_ready=True, balancing=False),
                dict(role="app", robot_ready=True, balancing=True), dict(battery_flag=3)]) as api,
              patch.object(robot_loop.time, "sleep"), patch("builtins.print")):
            robot_loop.wait_for_balance("host", None, None)
            self.assertEqual(api.call_count, 3)
            with self.assertRaises(robot_loop.RobotError):
                robot_loop.wait_for_balance("host", None, None)

    def test_standby_is_not_a_balance_sample(self):
        active = [dict(angle=5.5, angle_zeropoint=5.5, balancing=True)] * 5
        self.assertEqual(robot_loop.metrics(active)["score"], 0)
        idle = active + [dict(angle=5.5, balancing=False)]
        with (patch.object(robot_loop, "api", return_value={"low_p": [1]}) as api,
              patch.object(robot_loop, "sample", side_effect=[idle, active, idle]),
              patch.object(robot_loop.time, "sleep"), patch("builtins.print")):
            with self.assertRaises(robot_loop.RobotError):
                robot_loop.tune("host", None, None, armed=True)
            self.assertEqual(api.call_count, 1)
            with self.assertRaises(robot_loop.RobotError):
                robot_loop.tune("host", None, None, armed=True)
            self.assertEqual(api.call_args.kwargs["payload"], {"low_p": [1]})

    def test_verify_running_app_over_http(self):
        image = bytes(range(128))
        boot = dict(role="boot", boot_id="123")
        installed = dict(role="app", ota_proto=2, running="ota_1", next_boot="ota_1",
                         sha256=image[-32:].hex())
        with (patch.object(robot_loop, "read_image", return_value=image),
              patch.object(robot_loop, "probe", return_value=("app", {"running": "ota_0"})),
              patch.object(robot_loop, "api", return_value=dict(ok=True, reboot=True)),
              patch.object(robot_loop, "wait_for", side_effect=[boot, installed, boot,
                           dict(installed, sha256="wrong")]),
              patch.object(robot_loop, "upload_boot", return_value={"target": "ota_1"}) as upload,
              patch("builtins.print")):
            result = robot_loop.flash("robot", "u", "p", __file__)
            self.assertEqual(result["running_after"], "ota_1")
            upload.assert_called_once_with("robot", "u", "p", image, "ota_1", "123", "robot")
            with self.assertRaises(robot_loop.RobotError):
                robot_loop.flash("robot", "u", "p", __file__)


class LanTests(unittest.TestCase):
    def setUp(self):
        self.calls = []
        self.health = dict(ok=True, role="boot", boot_id="123")
        self.status = dict(self.health, running="factory", lan_ota=1, target="ota_0")
        self.image = bytes(range(256)) * 300
        self.result = dict(ok=True, target="ota_0", bytes=len(self.image), reboot=True)
        test = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass

            def do_GET(self):
                body = self.rfile.read(int(self.headers.get("Content-Length", 0)))
                test.calls.append((self.path, self.headers, body))
                if test.health is None:
                    self.send_response(302)
                    self.send_header("Location", "/elsewhere")
                    self.end_headers()
                    return
                self.send_response(200)
                self.end_headers()
                reply = {"/api/health": test.health, "/api/status": test.status,
                         "/api/flash": test.result}[self.path]
                self.wfile.write(json.dumps(reply).encode())

            do_POST = do_GET

        server = HTTPServer(("127.0.0.1", 0), Handler)
        self.host = "127.0.0.1:%d" % server.server_port
        thread = threading.Thread(target=server.serve_forever, args=(0.01,), daemon=True)
        thread.start()
        self.addCleanup(server.server_close)
        self.addCleanup(thread.join)
        self.addCleanup(server.shutdown)

    def upload(self):
        return robot_loop.upload_boot(self.host, "u", "p", self.image, "ota_0", "123")

    def test_camera_port_and_slot(self):
        self.assertEqual(robot_loop.endpoint("wheelcam.local", "camera"), "wheelcam.local:8081")
        self.health.update(board="camera", port=8081)
        self.status.update(board="camera", port=8081, offset=0x160000)
        with self.assertRaises(robot_loop.RobotError):
            self.upload()
        self.assertEqual(len(self.calls), 1)
        self.assertEqual(robot_loop.upload_boot(self.host, "u", "p", self.image, "ota_0",
                                                "123", "camera"), self.result)
        self.status["offset"] = 0x210000
        with self.assertRaises(robot_loop.RobotError):
            robot_loop.upload_boot(self.host, "u", "p", self.image, "ota_0", "123", "camera")
        self.assertEqual(sum(call[0] == "/api/flash" for call in self.calls), 1)

    def test_stream(self):
        self.assertEqual(self.upload(), self.result)
        self.assertEqual([x[0] for x in self.calls], ["/api/health", "/api/status", "/api/flash"])
        self.assertNotIn("Authorization", self.calls[0][1])
        _, headers, body = self.calls[-1]
        self.assertEqual(headers["Authorization"], "Basic dTpw")
        self.assertEqual(headers["X-Robot-Boot"], "123")
        self.assertEqual(headers["Content-Type"], "application/octet-stream")
        self.assertEqual(body, self.image)

    def test_identity_before_credentials(self):
        self.health["boot_id"] = "old"
        with self.assertRaises(robot_loop.RobotError):
            self.upload()
        self.assertEqual(len(self.calls), 1)
        self.assertNotIn("Authorization", self.calls[0][1])

    def test_no_redirect(self):
        self.health = None
        with self.assertRaises(robot_loop.RobotError):
            self.upload()
        self.assertEqual(len(self.calls), 1)

    def test_target_check_before_post(self):
        self.status["target"] = "ota_1"
        with self.assertRaises(robot_loop.RobotError):
            self.upload()
        self.assertEqual(len(self.calls), 2)

    def test_incomplete_upload(self):
        self.result["bytes"] -= 1
        with self.assertRaises(robot_loop.RobotError):
            self.upload()

    def test_post_disconnect_requires_matching_app_without_replay(self):
        error = robot_loop.RobotError("upload timeout")
        error.__cause__ = TimeoutError()
        reset = robot_loop.RobotError("connection reset")
        reset.__cause__ = ConnectionResetError()
        app = dict(role="app", ota_proto=2, running="ota_0", next_boot="ota_0",
                   sha256=self.image[-32:].hex())
        with (patch.object(robot_loop, "read_image", return_value=self.image),
              patch.object(robot_loop, "probe", return_value=("boot", self.health)),
              patch.object(robot_loop, "api", side_effect=[
                  self.health, self.status, error, self.health, self.status, reset]) as api,
              patch.object(robot_loop, "wait_for", side_effect=[app, dict(app, sha256="wrong")]),
              patch("builtins.print")):
            self.assertTrue(robot_loop.flash(self.host, "u", "p", __file__)["ok"])
            with self.assertRaises(robot_loop.RobotError):
                robot_loop.flash(self.host, "u", "p", __file__)
            self.assertEqual([c.args[3] for c in api.call_args_list],
                             ["/api/health", "/api/status", "/api/flash"] * 2)


if __name__ == "__main__":
    unittest.main()
