#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""BLE 升级闭环脚本（无需路由器，电脑 <-> ESP32-S3 直连）

依赖：pip install bleak
用法：
  python tools/ble_loop.py scan
  python tools/ble_loop.py probe
  python tools/ble_loop.py flash --firmware app/.pio/build/esp32s3/firmware.bin
  python tools/ble_loop.py telemetry --seconds 3
  python tools/ble_loop.py config
  python tools/ble_loop.py tune --rounds 2 --armed --persist

GATT 服务（兼容原厂 NUS）：
  6E400001-B5A3-F393-E0A9-E50E24DCCA9E  Service
  6E400002-...  RX  WRITE / WRITE_NR    JSON 命令
  6E400003-...  TX  NOTIFY              JSON 响应
  6E400004-...  FW  WRITE_NR            裸二进制固件分片
"""
import argparse
import asyncio
import json
import math
import sys
import time
import zlib

try:
    from bleak import BleakClient, BleakScanner
except ImportError:
    print("缺少 bleak，请先执行: pip install bleak", file=sys.stderr)
    sys.exit(2)

SERVICE_UUID = "6E400001-B5A3-F393-E0A9-E50E24DCCA9E"
RX_UUID      = "6E400002-B5A3-F393-E0A9-E50E24DCCA9E"
TX_UUID      = "6E400003-B5A3-F393-E0A9-E50E24DCCA9E"
FW_UUID      = "6E400004-B5A3-F393-E0A9-E50E24DCCA9E"

DEFAULT_NAME = "ZHX_TEC"
DEFAULT_PASS = "12345678"


class BleRobot:
    def __init__(self, client, password=DEFAULT_PASS):
        self.client = client
        self.password = password
        self.rx_buf = ""
        self.queue = asyncio.Queue()
        self.authed = False

    async def connect(self):
        await self.client.connect()
        await self.client.start_notify(TX_UUID, self._on_notify)
        # 给设备一点时间完成 MTU 协商
        await asyncio.sleep(0.15)
        return self

    async def disconnect(self):
        try:
            await self.client.stop_notify(TX_UUID)
        except Exception:
            pass
        try:
            await self.client.disconnect()
        except Exception:
            pass

    def _on_notify(self, _char, data):
        text = data.decode("utf-8", "replace") if isinstance(data, (bytes, bytearray)) else str(data)
        self.rx_buf += text
        while "\n" in self.rx_buf:
            line, self.rx_buf = self.rx_buf.split("\n", 1)
            line = line.strip()
            if not line:
                continue
            try:
                self.queue.put_nowait(json.loads(line))
            except ValueError:
                pass

    @property
    def chunk_size(self):
        mtu = getattr(self.client, "mtu_size", 0) or 23
        return max(20, min(mtu - 3, 500))

    async def send(self, obj):
        payload = (json.dumps(obj, separators=(",", ":")) + "\n").encode("utf-8")
        await self.client.write_gatt_char(RX_UUID, payload, response=False)

    async def recv(self, timeout=5.0, ignore_events=True):
        loop = asyncio.get_running_loop()
        deadline = loop.time() + timeout
        while True:
            remaining = deadline - loop.time()
            if remaining <= 0:
                raise TimeoutError("等待 BLE 响应超时")
            msg = await asyncio.wait_for(self.queue.get(), remaining)
            if ignore_events and "evt" in msg:
                continue
            return msg

    async def cmd(self, obj, timeout=5.0):
        await self.send(obj)
        return await self.recv(timeout)

    async def auth(self):
        r = await self.cmd({"cmd": "auth", "pass": self.password})
        if not r.get("ok"):
            raise RuntimeError("BLE 鉴权失败: %s" % r)
        self.authed = True
        return r

    async def ensure_auth(self):
        if not self.authed:
            await self.auth()

    async def flash(self, firmware_path, progress=True):
        with open(firmware_path, "rb") as f:
            image = f.read()
        if not image:
            raise ValueError("固件文件为空")
        await self.ensure_auth()
        crc = zlib.crc32(image) & 0xFFFFFFFF
        chunk = self.chunk_size
        t0 = time.time()
        r = await self.cmd({"cmd": "fw_begin", "size": len(image), "crc": crc}, timeout=10)
        if not r.get("ok"):
            raise RuntimeError("fw_begin 失败: %s" % r)
        if progress:
            print("MTU=%s, 分包=%d 字节, 总长=%d 字节, CRC=0x%08X" %
                  (getattr(self.client, "mtu_size", "?"), chunk, len(image), crc), flush=True)
            print("等待设备擦除 OTA 分区（fw_ready）...", flush=True)
        deadline = time.time() + 120.0
        while True:
            remain = deadline - time.time()
            if remain <= 0:
                raise TimeoutError("等待 fw_ready 超时（擦除 OTA 分区未完成）")
            try:
                msg = await self.recv(min(5.0, remain), ignore_events=False)
            except TimeoutError:
                continue                      # 擦除 OTA 分区期间设备不会回话，继续等
            if msg.get("action") == "fw_ready":
                break
            if msg.get("ok") is False:
                raise RuntimeError("fw_ready 失败: %s" % msg)

        acked = 0
        for i in range(0, len(image), chunk):
            await self.client.write_gatt_char(FW_UUID, image[i:i + chunk], response=False)
            # WRITE_NR 无流控：必须节流，否则 BLE 写入队列溢出导致设备丢包
            await asyncio.sleep(0.008)
            # 消费通知：设备报错立即中止，进度事件用于观测
            while not self.queue.empty():
                try:
                    msg = self.queue.get_nowait()
                except asyncio.QueueEmpty:
                    break
                if msg.get("ok") is False:
                    raise RuntimeError("设备报告错误: %s" % msg)
                if msg.get("evt") == "fw_progress":
                    acked = msg.get("written", acked)
            if progress and (i // chunk) % 200 == 0:
                print("  已发送 %d/%d (%.1f%%), 设备确认 %d" %
                      (i + min(chunk, len(image) - i), len(image),
                       100.0 * (i + chunk) / len(image), acked), flush=True)

        # 最后一包后留出设备处理时间
        await asyncio.sleep(0.5)
        while not self.queue.empty():
            try:
                msg = self.queue.get_nowait()
            except asyncio.QueueEmpty:
                break
            if msg.get("ok") is False:
                raise RuntimeError("设备报告错误: %s" % msg)
            if msg.get("evt") == "fw_progress":
                acked = msg.get("written", acked)
        if progress:
            print("发送完成，设备累计确认 %d/%d 字节" % (acked, len(image)), flush=True)

        r = await self.cmd({"cmd": "fw_end", "reboot": True}, timeout=30)
        if not r.get("ok"):
            raise RuntimeError("fw_end 失败: %s" % r)
        if progress:
            print("写入完成，用时 %.1fs，设备即将重启进入 APP" % (time.time() - t0), flush=True)
        return r


async def find_device(name=DEFAULT_NAME, timeout=20.0):
    loop = asyncio.get_running_loop()
    deadline = loop.time() + timeout
    while loop.time() < deadline:
        devices = await BleakScanner.discover(timeout=2.0)
        for d in devices:
            if d.name == name:
                return d
        await asyncio.sleep(0.3)
    return None


async def cmd_scan(args):
    print("扫描 BLE 设备（名称 %s）..." % args.name, flush=True)
    devices = await BleakScanner.discover(timeout=args.timeout)
    found = [d for d in devices if d.name and (args.name in d.name or "ZHX" in d.name)]
    for d in found:
        print("  %s  %s  %s" % (d.name, d.address, getattr(d, "details", {})))
    if not found:
        print("未发现目标设备；确认机器人已上电、BLE 广播开启")


async def cmd_probe(args):
    d = await find_device(args.name)
    if d is None:
        print("未找到 %s" % args.name)
        return 1
    async with BleakClient(d.address) as client:
        bot = await BleRobot(client, args.password).connect()
        ping = await bot.cmd({"cmd": "ping"})
        print("ping:", json.dumps(ping, ensure_ascii=False))
        await bot.auth()
        st = await bot.cmd({"cmd": "status"})
        print("status:", json.dumps(st, ensure_ascii=False))
    return 0


async def cmd_flash(args):
    d = await find_device(args.name, timeout=args.wait)
    if d is None:
        print("未找到 %s" % args.name)
        return 1
    # 先连接一次判断当前角色；如果已经是 BOOT 则直接刷
    async with BleakClient(d.address) as client:
        bot = await BleRobot(client, args.password).connect()
        ping = await bot.cmd({"cmd": "ping"})
        role = ping.get("role", "?")
        print("当前角色:", role, "MTU:", getattr(client, "mtu_size", "?"))
        if role == "app":
            await bot.auth()
            r = await bot.cmd({"cmd": "ota_enter"})
            print("请求进入 BOOT:", r)
        await bot.disconnect()

    # 等待设备重启并重新广播（BOOT 与 APP 同名 ZHX_TEC）
    print("等待 BOOT 重新广播...", flush=True)
    await asyncio.sleep(2.0)
    d2 = await find_device(args.name, timeout=args.wait)
    if d2 is None:
        print("超时：未发现重启后的 BLE 广播")
        return 1
    async with BleakClient(d2.address) as client:
        bot = await BleRobot(client, args.password).connect()
        ping = await bot.cmd({"cmd": "ping"})
        print("重连角色:", ping.get("role"))
        if ping.get("role") != "boot":
            if not args.force:
                print("当前不是 BOOT 角色，拒绝直接写分区（加 --force 可跳过检查）")
                return 1
        await bot.flash(args.firmware)
    return 0


async def cmd_telemetry(args):
    d = await find_device(args.name)
    if d is None:
        print("未找到 %s" % args.name)
        return 1
    async with BleakClient(d.address) as client:
        bot = await BleRobot(client, args.password).connect()
        await bot.auth()
        end = time.time() + args.seconds
        samples = []
        while time.time() < end:
            r = await bot.cmd({"cmd": "telemetry"})
            if r.get("role") == "app" and "angle" in r:
                samples.append(float(r["angle"]))
                print("t=%s angle=%.3f gyro=%.3f lqr_u=%.3f" %
                      (r.get("t_ms"), r["angle"], r.get("gyro", 0), r.get("lqr_u", 0)))
            await asyncio.sleep(args.interval)
        if samples:
            rms = math.sqrt(sum(x * x for x in samples) / len(samples))
            print("样本=%d RMS倾角=%.4f" % (len(samples), rms))
    return 0


async def cmd_config(args):
    d = await find_device(args.name)
    if d is None:
        print("未找到 %s" % args.name)
        return 1
    async with BleakClient(d.address) as client:
        bot = await BleRobot(client, args.password).connect()
        await bot.auth()
        if args.set:
            obj = {"cmd": "config_set"}
            for kv in args.set:
                k, v = kv.split("=", 1)
                try:
                    obj[k] = json.loads(v)
                except ValueError:
                    obj[k] = v
            obj["persist"] = bool(args.persist)
            print(await bot.cmd(obj))
        else:
            print(json.dumps(await bot.cmd({"cmd": "config"}), ensure_ascii=False, indent=2))
    return 0


async def cmd_tune(args):
    """BLE 坐标下降试调 angle_zero_low / angle_zero_high"""
    d = await find_device(args.name)
    if d is None:
        print("未找到 %s" % args.name)
        return 1
    async with BleakClient(d.address) as client:
        bot = await BleRobot(client, args.password).connect()
        await bot.auth()
        cfg = await bot.cmd({"cmd": "config"})
        if "angle_zero_low" not in cfg:
            print("配置读取失败:", cfg)
            return 1

        async def score():
            vals = []
            for _ in range(max(3, args.samples)):
                r = await asyncio.wait_for(bot.cmd({"cmd": "telemetry"}), 5.0)
                vals.append(float(r.get("angle", 0)))
            return math.sqrt(sum(v * v for v in vals) / len(vals))

        for target in (["angle_zero_low", "angle_zero_high"] if args.height == "both" else ["angle_zero_%s" % args.height]):
            best = float(cfg.get(target, 0))
            best_s = await score()

            print("%s 初始=%.4f score=%.4f" % (target, best, best_s), flush=True)
            for step in args.steps:
                if not args.armed:
                    print("  [dry-run] 候选 %.4f / %.4f" % (best + step, best - step))
                    continue
                for cand in (best + step, best - step):
                    r = await bot.cmd({"cmd": "config_set", target: cand, "persist": False})
                    if not r.get("ok"):
                        print("  写入失败:", r)
                        continue
                    s = await score()
                    print("  %s=%.4f -> score=%.4f" % (target, cand, s), flush=True)
                    if s < best_s:
                        best_s, best = s, cand
                await bot.cmd({"cmd": "config_set", target: best, "persist": False})
            if args.armed and args.persist:
                await bot.cmd({"cmd": "config_set", target: best, "persist": True})
            print("%s 最优=%.4f score=%.4f" % (target, best, best_s), flush=True)
    return 0


async def main_async(args):
    return await {
        "scan": cmd_scan,
        "probe": cmd_probe,
        "flash": cmd_flash,
        "telemetry": cmd_telemetry,
        "config": cmd_config,
        "tune": cmd_tune,
    }[args.action](args)


def main():
    p = argparse.ArgumentParser(description="轮腿机器人 BLE 升级闭环")
    p.add_argument("--name", default=DEFAULT_NAME, help="BLE 设备名（默认 ZHX_TEC）")
    p.add_argument("--pass", dest="password", default=DEFAULT_PASS, help="OTA 密码")
    sub = p.add_subparsers(dest="action", required=True)

    s = sub.add_parser("scan"); s.add_argument("--timeout", type=float, default=5.0)
    sub.add_parser("probe")
    f = sub.add_parser("flash")
    f.add_argument("--firmware", required=True)
    f.add_argument("--wait", type=float, default=25.0)
    f.add_argument("--force", action="store_true")
    t = sub.add_parser("telemetry")
    t.add_argument("--seconds", type=float, default=3.0)
    t.add_argument("--interval", type=float, default=0.25)
    c = sub.add_parser("config")
    c.add_argument("--set", nargs="+", metavar="KEY=VALUE")
    c.add_argument("--persist", action="store_true")
    u = sub.add_parser("tune")
    u.add_argument("--rounds", type=int, default=1)
    u.add_argument("--samples", type=int, default=4)
    u.add_argument("--steps", nargs="+", type=float, default=[0.5, -0.5])
    u.add_argument("--height", choices=["low", "high", "both"], default="low")
    u.add_argument("--armed", action="store_true", help="允许实际下发试参")
    u.add_argument("--persist", action="store_true")

    args = p.parse_args()
    try:
        rc = asyncio.run(main_async(args))
    except KeyboardInterrupt:
        rc = 130
    except Exception as e:
        import traceback
        traceback.print_exc()
        print("错误: %s" % e, file=sys.stderr)
        rc = 1
    sys.exit(rc or 0)


if __name__ == "__main__":
    main()
