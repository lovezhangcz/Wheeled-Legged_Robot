#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""BLE 升级闭环脚本（默认蓝牙直连，可选 Wi-Fi 传输固件）

依赖：pip install bleak
用法：
  python tools/ble_loop.py scan
  python tools/ble_loop.py probe
  python tools/ble_loop.py wifi --ssid "2.4 GHz 网络名称"
  python tools/ble_loop.py flash --transport wifi --firmware firmware/app_maintenance.bin
  python tools/ble_loop.py flash --firmware app/.pio/build/esp32s3/firmware.bin
  python tools/ble_loop.py telemetry --seconds 3
  python tools/ble_loop.py config
  python tools/ble_loop.py tune --rounds 2 --armed --persist

GATT 服务（兼容原厂 NUS）：
  6E400001-B5A3-F393-E0A9-E50E24DCCA9E  Service
  6E400002-...  RX  WRITE / WRITE_NR    JSON 命令
  6E400003-...  TX  NOTIFY              JSON 响应
  6E400004-...  FW  WRITE_NR            LE32 文件偏移 + 固件分片
"""
import argparse
import asyncio
import getpass
import ipaddress
import os
import json
import math
import struct
import sys
import time
import zlib
from contextlib import asynccontextmanager, suppress

if __package__:
    from .ota_image import NAMES, OFFSETS, check_board, endpoint, read_image, verify_app
else:
    from ota_image import NAMES, OFFSETS, check_board, endpoint, read_image, verify_app

try:
    from bleak import BleakClient, BleakScanner
    from bleak.exc import BleakError
except ImportError:
    print("缺少 bleak，请先执行: pip install bleak", file=sys.stderr)
    sys.exit(2)

SERVICE_UUID = "6E400001-B5A3-F393-E0A9-E50E24DCCA9E"
RX_UUID      = "6E400002-B5A3-F393-E0A9-E50E24DCCA9E"
TX_UUID      = "6E400003-B5A3-F393-E0A9-E50E24DCCA9E"
FW_UUID      = "6E400004-B5A3-F393-E0A9-E50E24DCCA9E"

DEFAULT_NAME = NAMES["robot"]
DEFAULT_PASS = os.environ.get("ROBOT_PASS", "12345678")


class BleRobot:
    def __init__(self, client, password=DEFAULT_PASS):
        self.client = client
        self.password = password
        self.rx_buf = b""
        self.queue = asyncio.Queue()
        self.authed = False

    async def connect(self):
        if not self.client.is_connected:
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
        self.rx_buf += bytes(data)
        while b"\n" in self.rx_buf:
            line, self.rx_buf = self.rx_buf.split(b"\n", 1)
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
        payload = (json.dumps(obj, ensure_ascii=False, separators=(",", ":")) + "\n").encode("utf-8")
        for i in range(0, len(payload), self.chunk_size):
            await asyncio.wait_for(self.client.write_gatt_char(
                RX_UUID, payload[i:i + self.chunk_size], response=True), 10)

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

    async def flash(self, image, progress=True):
        await self.ensure_auth()
        crc = zlib.crc32(image)
        t0 = time.monotonic()
        ready = await self.cmd({"cmd": "fw_begin", "proto": 2,
                                "size": len(image), "crc": crc}, timeout=10)
        if (not ready.get("ok") or ready.get("action") != "fw_ready"
                or ready.get("size") != len(image) or ready.get("crc") != crc):
            raise RuntimeError(f"设备未就绪，请检查 BOOT 版本和分区 {ready}")
        chunk = min(self.chunk_size, ready["mtu"] - 3) - 4
        window = min(12, ready["window"])
        if chunk <= 0 or window <= 0:
            raise RuntimeError(f"错误的分片参数 {ready}")
        if progress:
            print(f"MTU={ready['mtu']} 载荷={chunk} 窗口={window} "
                  f"总长={len(image)} CRC32={crc:08x}", flush=True)

        acked = rolling = stalls = 0
        report_at = 0
        while acked < len(image):
            end = min(len(image), acked + chunk * window)
            for pos in range(acked, end, chunk):
                packet = struct.pack("<I", pos) + image[pos:pos + chunk]
                await asyncio.wait_for(self.client.write_gatt_char(
                    FW_UUID, packet, response=False), 10)
            # 控制帧和数据帧共用设备 FIFO。只接受已落盘的连续前缀。
            ack = await self.cmd({"cmd": "fw_sync"}, timeout=10)
            n = ack.get("written")
            if (not ack.get("ok") or ack.get("action") != "fw_sync"
                    or not isinstance(n, int) or not acked <= n <= end):
                raise RuntimeError(f"无效的写入确认 {ack}")
            rolling = zlib.crc32(image[acked:n], rolling)
            if rolling != ack.get("crc"):
                raise RuntimeError(f"偏移 {n} 累计 CRC 错误 {ack}")
            stalls = stalls + 1 if n == acked else 0
            if stalls >= 4:
                raise RuntimeError(f"设备写入停在 {n}，已停止发送")
            if n < end:
                window = max(1, window // 2)
                if progress:
                    print(f"从 {n} 补发，窗口缩至 {window}", flush=True)
            acked = n
            if progress and (acked >= report_at or acked == len(image)):
                print(f"  已确认 {acked}/{len(image)} ({acked / len(image):.1%})"
                      f"  {time.monotonic() - t0:.1f}s", flush=True)
                report_at = acked + 100000

        result = await self.cmd({"cmd": "fw_end", "reboot": True}, timeout=30)
        if not result.get("ok") or result.get("action") != "fw_end" or not result.get("reboot"):
            raise RuntimeError(f"提交固件失败 {result}")
        return result


async def find_device(name=DEFAULT_NAME, timeout=20.0, address=None):
    loop = asyncio.get_running_loop()
    deadline = loop.time() + timeout
    while loop.time() < deadline:
        devices = await BleakScanner.discover(timeout=2.0)
        matches = [d for d in devices if d.name == name and
                   (not address or d.address.lower() == address.lower())]
        if len(matches) > 1:
            raise RuntimeError("存在同名设备，请用 --address 指定目标")
        if matches:
            return matches[0]
        await asyncio.sleep(0.3)
    return None


def selected_board(args):
    return getattr(args, "board", "robot")


async def cmd_scan(args):
    print("扫描 BLE 设备（名称 %s）..." % args.name, flush=True)
    devices = await BleakScanner.discover(timeout=args.timeout)
    found = [d for d in devices if d.name == args.name]
    for d in found:
        print("  %s  %s" % (d.name, d.address))
    if not found:
        print("未发现目标设备，请确认供电和 BLE 广播")


@asynccontextmanager
async def connection(args, role=None):
    """每次重启重新发现同一台设备，重试瞬时连接错误。写入过程绝不隐式重放。"""
    deadline = time.monotonic() + getattr(args, "wait", 30)
    last = "未发现广播"
    while time.monotonic() < deadline:
        d = await find_device(args.name, 2, args.address)
        if not d:
            continue
        args.address = d.address
        bot = BleRobot(BleakClient(d, timeout=10), args.password)
        try:
            await asyncio.wait_for(bot.connect(), 15)
            ping = await bot.cmd({"cmd": "ping"})
            check_board(ping, selected_board(args))
            if role and ping.get("role") != role:
                raise ConnectionError(f"仍处于 {ping.get('role')} 模式")
            await bot.auth()
            status = await bot.cmd({"cmd": "status"})
            check_board(status, selected_board(args))
            if status.get("role") != ping.get("role") or status.get("role") not in ("app", "boot"):
                raise RuntimeError(f"设备角色异常 {status}")
        except (BleakError, OSError, asyncio.TimeoutError) as exc:
            last = repr(exc)
            await bot.disconnect()
            await asyncio.sleep(0.5)
            continue
        except BaseException:
            await bot.disconnect()
            raise
        try:
            yield bot, status
        finally:
            await bot.disconnect()
        return
    raise TimeoutError(f"连接 {args.address or args.name} {role or ''} 超时，{last}")


async def cmd_probe(args):
    async with connection(args) as (bot, status):
        print(args.address, "MTU", bot.client.mtu_size)
        print("status:", json.dumps(status, ensure_ascii=False))
    return 0


def update_target(status, source):
    target = status.get("target")
    offsets = OFFSETS.get(status.get("board", "robot"), {})
    if (status.get("proto") != 2 or status.get("running") != "factory"
            or target not in offsets or status.get("offset") != offsets[target]
            or target == source or target == status.get("last_app")):
        raise RuntimeError(f"需要新版 factory BOOT 和非当前目标槽 {status}")
    return target


async def push_image(bot, status, image, source):
    target = update_target(status, source)
    print(f"BOOT -> {target}", flush=True)
    try:
        await bot.flash(image)
    except Exception:
        if bot.client.is_connected:
            with suppress(Exception):
                await asyncio.wait_for(bot.cmd({"cmd": "fw_abort"}), 3)
        raise
    return target


@asynccontextmanager
async def boot_connection(args, previous=None, image=None):
    async with connection(args) as (bot, status):
        if previous:
            verify_app(status, previous, image, selected_board(args))
        if status["role"] == "boot":
            yield bot, status, None
            return
        source = status["running"]
        result = await bot.cmd({"cmd": "ota_enter"})
        if not result.get("ok") or not result.get("reboot"):
            raise RuntimeError(f"进入 BOOT 失败 {result}")
    await asyncio.sleep(2.5)
    async with connection(args, "boot") as (bot, status):
        yield bot, status, source


def wifi_request(ssid, password):
    if not 1 <= len(ssid.encode()) <= 32 or "\x00" in ssid:
        raise ValueError("Wi-Fi 名称须为 1 到 32 个 UTF-8 字节")
    n = len(password.encode())
    if "\x00" in password or (n and not 8 <= n <= 63 and
            not (n == 64 and all(c in "0123456789abcdefABCDEF" for c in password))):
        raise ValueError("Wi-Fi 密码需为 8 到 63 字节或 64 位十六进制，开放网络可留空")
    return {"cmd": "wifi_set", "ssid": ssid, "pass": password}


async def wait_wifi(bot, configuring=False):
    for _ in range(35):
        net = await bot.cmd({"cmd": "wifi_status"})
        if not net.get("ok") or not net.get("boot_id"):
            raise RuntimeError("BOOT 不支持 Wi-Fi 配网，请先更新 factory")
        if configuring and net.get("result") in ("connect_failed", "save_failed"):
            raise RuntimeError("连接或保存失败，请检查 2.4 GHz 网络名称、密码和信号")
        if net.get("connected") and net.get("saved") and (not configuring or net["result"] == "saved"):
            ip = ipaddress.IPv4Address(net["ip"])
            if ip.is_unspecified or ip.is_loopback or ip.is_multicast or int(ip) == 0xffffffff:
                raise RuntimeError("设备未取得有效的局域网地址")
            return net
        if not configuring and not net.get("saved"):
            raise RuntimeError("尚未保存 Wi-Fi，请先运行 wifi 配网")
        await asyncio.sleep(0.8)
    raise TimeoutError("BOOT 等待局域网连接超时，BLE 仍可用于重新配网")


async def provision(args, ssid, password):
    request = wifi_request(ssid, password)
    async with boot_connection(args) as (bot, status, _):
        if status.get("lan_ota") != 1:
            raise RuntimeError("请先更新支持局域网升级的 BOOT")
        result = await bot.cmd(request, timeout=10)
        if not result.get("ok") or result.get("action") != "wifi_set":
            raise RuntimeError("BOOT 拒绝配网，请确认设备空闲")
        return await wait_wifi(bot, configuring=True)


async def cmd_wifi(args):
    if args.ssid is None:
        async with boot_connection(args) as (bot, _, _):
            net = await wait_wifi(bot)
    else:
        password = "" if args.open_network else getpass.getpass("2.4 GHz Wi-Fi 密码: ")
        net = await provision(args, args.ssid, password)
    print(f"BOOT 已连接并保存网络  http://{endpoint(net['ip'], selected_board(args))}/")
    return 0


def lan_upload(net, args, image, target):
    if __package__:
        from .robot_loop import upload_boot
    else:
        from robot_loop import upload_boot
    board = selected_board(args)
    check_board(net, board)
    return upload_boot(endpoint(net["ip"], board), args.user, args.password,
                       image, target, net["boot_id"], board)


async def cmd_flash(args):
    board = selected_board(args)
    image = read_image(args.firmware, board)
    previous = None
    for i in range(args.repeat):
        net = None
        async with boot_connection(args, previous, image) as (bot, status, source):
            print(f"[{i+1}/{args.repeat}] {args.address} 当前 {source or 'factory'}", flush=True)
            if getattr(args, "transport", "ble") == "wifi":
                target = update_target(status, source)
                if status.get("lan_ota") != 1:
                    raise RuntimeError("请先更新支持局域网升级的 BOOT")
                net = await wait_wifi(bot)
            else:
                target = await push_image(bot, status, image, source)
        # 先释放 BLE 连接，减少与 ESP32 2.4 GHz Wi-Fi 的射频竞争。
        if net is not None:
            print(f"Wi-Fi {endpoint(net['ip'], board)} -> {target}  {len(image)} 字节", flush=True)
            started = time.monotonic()
            result = await asyncio.to_thread(lan_upload, net, args, image, target)
            if not result.get("unconfirmed"):
                print(f"局域网写入完成，用时 {time.monotonic()-started:.1f}s", flush=True)
        print("等待重启并校验 APP...", flush=True)
        await asyncio.sleep(2.5)
        async with connection(args, "app") as (_, status):
            verify_app(status, target, image, board)
            previous = target
            print("验证成功", json.dumps(status, ensure_ascii=False), flush=True)
    return 0


async def cmd_telemetry(args):
    d = await find_device(args.name, address=args.address)
    if d is None:
        print("未找到 %s" % args.name)
        return 1
    async with BleakClient(d) as client:
        bot = await BleRobot(client, args.password).connect()
        await bot.auth()
        end = time.time() + args.seconds
        samples = []
        while time.time() < end:
            r = await bot.cmd({"cmd": "telemetry"})
            if r.get("ok") is False:
                raise RuntimeError(f"遥测不可用 {r}")
            if r.get("role") == "app" and "angle" in r:
                samples.append(float(r["angle"]))
                print("t=%s balancing=%s battery=%s angle=%.3f gyro=%.3f lqr_u=%.3f" %
                      (r.get("t_ms"), r.get("balancing", "?"), r.get("battery_flag", "?"),
                       r["angle"], r.get("gyro", 0), r.get("lqr_u", 0)))
            await asyncio.sleep(args.interval)
        if samples:
            rms = math.sqrt(sum(x * x for x in samples) / len(samples))
            print("样本=%d RMS倾角=%.4f" % (len(samples), rms))
    return 0


async def cmd_config(args):
    d = await find_device(args.name, address=args.address)
    if d is None:
        print("未找到 %s" % args.name)
        return 1
    async with BleakClient(d) as client:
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
    d = await find_device(args.name, address=args.address)
    if d is None:
        print("未找到 %s" % args.name)
        return 1
    async with BleakClient(d) as client:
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
                if "angle" not in r:
                    raise RuntimeError(f"遥测不可用 {r}")
                if r.get("balancing") is False:
                    raise RuntimeError("未处于平衡状态，停止试参")
                vals.append(float(r["angle"]))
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
                    try:
                        s = await score()
                    except Exception:
                        await bot.cmd({"cmd": "config_set", target: best, "persist": False})
                        raise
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
        "wifi": cmd_wifi,
        "flash": cmd_flash,
        "telemetry": cmd_telemetry,
        "config": cmd_config,
        "tune": cmd_tune,
    }[args.action](args)


def main():
    p = argparse.ArgumentParser(description="轮腿机器人 BLE 升级闭环")
    p.add_argument("--board", choices=NAMES, default="robot")
    p.add_argument("--name", help="覆盖目标默认 BLE 名称")
    p.add_argument("--address", help="指定 BLE 地址，重启后锁定同一设备")
    p.add_argument("--pass", dest="password", default=DEFAULT_PASS, help="OTA 密码")
    sub = p.add_subparsers(dest="action", required=True)

    s = sub.add_parser("scan"); s.add_argument("--timeout", type=float, default=5.0)
    sub.add_parser("probe")
    w = sub.add_parser("wifi", help="进入 BOOT，配置或查询已保存的 2.4 GHz 网络")
    w.add_argument("--ssid", help="指定新网络，省略则查询当前局域网地址")
    w.add_argument("--open-network", action="store_true", help="开放网络，不提示输入密码")
    f = sub.add_parser("flash")
    f.add_argument("--transport", choices=["ble", "wifi"], default="ble")
    f.add_argument("--user", default=os.environ.get("ROBOT_USER", "admin"), help="HTTP 登录名")
    f.add_argument("--firmware", required=True)
    f.add_argument("--wait", type=float, default=45.0)
    f.add_argument("--repeat", type=int, default=1, help="连续完整升级及重启校验次数")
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
    args.name = args.name or NAMES[args.board]
    if args.board == "camera" and args.action not in ("probe", "scan", "wifi", "flash"):
        p.error("摄像头不支持主板运动控制命令")
    if args.action == "wifi" and args.ssid is None and args.open_network:
        p.error("--open-network 需要指定 --ssid")
    if args.action == "flash" and args.repeat < 1:
        p.error("--repeat 必须大于零")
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
