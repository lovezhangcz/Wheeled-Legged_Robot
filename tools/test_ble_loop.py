"""Run from codework with py -m unittest discover -s tools."""
from argparse import Namespace
import hashlib
import json
import struct
import tempfile
import unittest
import zlib
from pathlib import Path
from unittest.mock import AsyncMock, patch

if __package__:
    from . import ble_loop
else:
    import ble_loop

BleRobot, FW_UUID, RX_UUID = ble_loop.BleRobot, ble_loop.FW_UUID, ble_loop.RX_UUID
push_image, read_image, verify_app = ble_loop.push_image, ble_loop.read_image, ble_loop.verify_app


class FakeBoot:
    mtu_size = 23
    is_connected = True

    def __init__(self):
        self.bot = BleRobot(self)
        self.rx = bytearray()
        self.written = bytearray()
        self.ended = False
        self.drop_once = None
        self.corrupt = False
        self.stall = False
        self.commands = []

    async def write_gatt_char(self, uuid, data, response):
        assert len(data) <= self.mtu_size - 3
        if uuid == FW_UUID:
            assert not response
            offset, = struct.unpack_from("<I", data)
            if self.stall:
                return
            if offset == self.drop_once:
                self.drop_once = None
                return
            if offset == len(self.written):
                self.written.extend(data[4:])
            return
        assert uuid == RX_UUID and response
        self.rx.extend(data)
        if not self.rx.endswith(b"\n"):
            return
        obj = json.loads(self.rx)
        self.rx.clear()
        cmd = obj["cmd"]
        self.commands.append(cmd)
        reply = dict(ok=True, action=cmd)
        if cmd == "fw_begin":
            assert obj["proto"] == 2
            self.size, self.crc = obj["size"], obj["crc"]
            reply.update(action="fw_ready", size=self.size, crc=self.crc,
                         window=12, mtu=self.mtu_size)
        if cmd == "fw_sync":
            reply.update(written=len(self.written),
                         crc=zlib.crc32(self.written) ^ self.corrupt)
        if cmd == "fw_end":
            assert len(self.written) == self.size and zlib.crc32(self.written) == self.crc
            self.ended = True
            reply.update(reboot=True)
        wire = (json.dumps(reply) + "\n").encode()
        for start in range(0, len(wire), 20):
            self.bot._on_notify(None, wire[start:start + 20])


class TestOta(unittest.IsolatedAsyncioTestCase):
    async def test_tune_restores_zero_on_balance_exit(self):
        bot = AsyncMock()
        bot.cmd.side_effect = [
            {"angle_zero_low": 5.5}, *[{"balancing": True, "angle": 5.5}] * 3,
            {"ok": True}, {"balancing": False, "angle": 5.5}, {"ok": True}]
        args = Namespace(name="test", address="test", password="", samples=3,
                         height="low", steps=[0.5], armed=True, persist=True)
        with (patch.object(ble_loop, "find_device", AsyncMock(return_value=object())),
              patch.object(ble_loop, "BleakClient"),
              patch.object(ble_loop.BleRobot, "connect", AsyncMock(return_value=bot)),
              patch("builtins.print")):
            with self.assertRaisesRegex(RuntimeError, "停止试参"):
                await ble_loop.cmd_tune(args)
        bot.cmd.assert_awaited_with({"cmd": "config_set", "angle_zero_low": 5.5, "persist": False})

    async def test_gap_small_mtu_and_short_tail(self):
        boot = FakeBoot()
        boot.drop_once = 48
        data = bytes(range(256)) * 4 + b"\0"
        await boot.bot.flash(data, progress=False)
        self.assertTrue(boot.ended)
        self.assertIsNone(boot.drop_once)
        self.assertEqual(boot.written, data)

    async def test_crc_and_no_progress_never_commit(self):
        for fault in ("corrupt", "stall"):
            boot = FakeBoot()
            setattr(boot, fault, True)
            with self.assertRaises(RuntimeError):
                await boot.bot.flash(bytes(222), progress=False)
            self.assertFalse(boot.ended)
            self.assertLessEqual(boot.commands.count("fw_sync"), 4)

    async def test_abort_on_error(self):
        boot = FakeBoot()
        boot.corrupt = True
        status = dict(proto=2, running="factory", target="ota_0",
                      last_app="ota_1", offset=0x210000)
        with self.assertRaises(RuntimeError):
            await push_image(boot.bot, status, bytes(512), "ota_1")
        self.assertEqual(boot.commands[-1], "fw_abort")

    async def test_refuse_source_slot_and_wrong_offset(self):
        bot = AsyncMock()
        status = dict(proto=2, running="factory", target="ota_1", offset=0x430000)
        with self.assertRaises(RuntimeError):
            await push_image(bot, status, b"", "ota_1")
        status["offset"] = 0x210000
        with self.assertRaises(RuntimeError):
            await push_image(bot, status, b"", "ota_0")
        bot.flash.assert_not_awaited()

    async def test_two_rounds_reconnect_and_alternate(self):
        await self.check_two_rounds("ble")

    async def test_two_rounds_wifi(self):
        await self.check_two_rounds("wifi")

    async def test_camera_rounds_on_both_transports(self):
        for transport in ("wifi", "ble"):
            await self.check_two_rounds(transport, "camera")

    async def check_two_rounds(self, transport, board="robot"):
        image = bytes(range(256)) * 14
        args = Namespace(board=board, name=ble_loop.NAMES[board], address=None, repeat=2, password="pw",
                         firmware="test.bin", transport=transport)
        roles = ["app", "boot", "app", "app", "boot", "app"]
        slots = ["ota_0", "ota_1", "ota_1", "ota_1", "ota_0", "ota_0"]
        sessions = []

        class Device(FakeBoot):
            mtu_size = 517

            def __init__(self, device, timeout):
                super().__init__()
                self.is_connected = False
                self.slot = slots[len(sessions)]
                self.role = roles[len(sessions)]
                sessions.append(self)

            async def connect(self):
                self.is_connected = True

            async def disconnect(self):
                self.is_connected = False

            async def start_notify(self, uuid, callback):
                self.bot = callback.__self__

            async def stop_notify(self, uuid):
                pass

            async def write_gatt_char(self, uuid, data, response):
                if uuid == RX_UUID:
                    cmd = json.loads(data)["cmd"]
                    msg = dict(ok=True, role=self.role)
                    if board == "camera":
                        msg.update(board=board, port=8081)
                    if cmd == "status":
                        if self.role == "app":
                            msg.update(ota_proto=2, running=self.slot, next_boot=self.slot,
                                       sha256=image[-32:].hex())
                        else:
                            msg.update(proto=2, running="factory", target=self.slot, lan_ota=1,
                                       offset=ble_loop.OFFSETS[board][self.slot])
                    if cmd == "wifi_status":
                        msg.update(connected=True, saved=True, ip="192.168.1.5", boot_id=self.slot)
                    if cmd == "ota_enter":
                        msg.update(reboot=True)
                    if cmd in ("ping", "status", "ota_enter", "auth", "wifi_status"):
                        self.commands.append(cmd)
                        self.bot._on_notify(None, (json.dumps(msg) + "\n").encode())
                        return
                await super().write_gatt_char(uuid, data, response)

        found = Namespace(address="test_address")
        def upload_without_ble(*_):
            self.assertFalse(sessions[-1].is_connected)
            return {"unconfirmed": True} if len(sessions) == 2 else {"ok": True}

        with (patch.object(ble_loop, "BleakClient", Device),
              patch.object(ble_loop, "find_device", AsyncMock(return_value=found)) as find,
              patch.object(ble_loop, "read_image", return_value=image),
              patch.object(ble_loop, "lan_upload", side_effect=upload_without_ble) as upload,
              patch.object(ble_loop.asyncio, "sleep", AsyncMock()),
              patch("builtins.print")):
            self.assertEqual(await ble_loop.cmd_flash(args), 0)
        self.assertEqual(len(sessions), 6)
        if transport == "wifi":
            self.assertEqual([c.args[3] for c in upload.call_args_list], ["ota_1", "ota_0"])
            for call in upload.call_args_list:
                net, _, raw, slot = call.args
                self.assertEqual(net["boot_id"], slot)
                self.assertEqual(raw, image)
        else:
            upload.assert_not_called()
        for call in find.await_args_list[1:]:
            self.assertEqual(call.args[2], found.address)
        for dev in sessions:
            self.assertFalse(dev.is_connected)
            if dev.role == "boot" and transport == "wifi":
                self.assertIn("wifi_status", dev.commands)
                self.assertFalse(dev.written)
            elif dev.role == "boot":
                self.assertEqual(dev.written, image)
                self.assertTrue(dev.ended)
        for index in (0, 3):
            self.assertIn("ota_enter", sessions[index].commands)

    def test_cross_flash_rejected(self):
        body = bytearray(512)
        body[0], body[23] = 0xe9, 1
        body[32:36] = bytes.fromhex("3254cdab")
        body.extend(b'"board":"camera","port":8081,"role":"app","ota_proto":2,"flash_mode":"dio"')
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp, "image.bin")
            path.write_bytes(body + hashlib.sha256(body).digest())
            read_image(path, "camera")
            with self.assertRaises(ValueError):
                read_image(path, "robot")
            body[12] = 9
            path.write_bytes(body + hashlib.sha256(body).digest())
            with self.assertRaises(ValueError):
                read_image(path, "camera")
        for identity in ({}, {"board": "robot", "port": 80}, {"board": "camera", "port": 80}):
            with self.assertRaises(RuntimeError):
                ble_loop.check_board(identity, "camera")

    def test_bad_image_before_connection(self):
        body = bytearray(512)
        body[0], body[12], body[23] = 0xe9, 9, 1
        body[32:36] = bytes.fromhex("3254cdab")
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp, "image.bin")
            path.write_bytes(body + hashlib.sha256(body).digest())
            with self.assertRaises(ValueError):
                read_image(path)
            body.extend(b'"ota_proto":2,"flash_mode":"dio"')
            path.write_bytes(body + hashlib.sha256(body).digest())
            self.assertEqual(read_image(path), path.read_bytes())
            path.write_bytes(body + bytes(32))
            with self.assertRaises(ValueError):
                read_image(path)

    def test_post_reboot_identity(self):
        image = bytes(range(32))
        good = dict(role="app", ota_proto=2, running="ota_1",
                    next_boot="ota_1", sha256=image.hex())
        verify_app(good, "ota_1", image)
        for key in ("role", "running", "next_boot", "sha256", "ota_proto"):
            with self.assertRaises(RuntimeError):
                verify_app({**good, key: "wrong"}, "ota_1", image)


if __name__ == "__main__":
    unittest.main()
