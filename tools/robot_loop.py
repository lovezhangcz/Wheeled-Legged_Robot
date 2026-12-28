#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
轮腿机器人 · 局域网自动闭环调试工具（仅依赖 Python 3 标准库）

设计目标：让电脑端的 AI / 脚本无需人工点击网页，即可完成
    编译 -> 推送固件 -> 重启校验 -> 采集遥测 -> 试调参数 -> 评估 -> 固化
的连续闭环。

旧静态地址默认 192.168.1.200。BLE 配网后请用 --host 指定 DHCP 分配的 IP。
可用 --host 或环境变量 ROBOT_HOST / ROBOT_USER / ROBOT_PASS 覆盖。

安全提示：
  1) 进入 BOOT 瞬间机器人会失去平衡，必须平放、支起或断电操作；
  2) 参数自动调优默认 dry-run（只评估不写入），需显式 --armed 才下发试参；
  3) 本脚本只负责网络侧闭环，无法物理扶起机器人，请确保在安全测试台上运行。

示例：
  python tools/robot_loop.py probe
  python tools/robot_loop.py flash --firmware app/.pio/build/esp32s3/firmware.bin
  python tools/robot_loop.py tune --seconds 3 --rounds 2 --armed --persist
  python tools/robot_loop.py loop --build --rounds 2 --armed
"""
import argparse
import base64
import json
import math
import os
import statistics
import subprocess
import sys
import time
import urllib.error
import urllib.request

if __package__:
    from .ota_image import NAMES, OFFSETS, check_board, endpoint, read_image, verify_app
else:
    from ota_image import NAMES, OFFSETS, check_board, endpoint, read_image, verify_app

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LOG_DIR = os.path.join(ROOT, "tools", "loop_logs")

DEFAULT_HOST = os.environ.get("ROBOT_HOST", "192.168.1.200")
DEFAULT_USER = os.environ.get("ROBOT_USER", "admin")
DEFAULT_PASS = os.environ.get("ROBOT_PASS", "12345678")

# 低腿/高腿 PID 数组顺序：[angle, gyro, distance, speed, yaw_angle, yaw_gyro, lqr_u]
DEFAULT_TUNE_KEYS = ["low_p[0]", "low_i[0]", "low_d[0]", "low_p[6]", "low_i[6]", "low_d[6]"]


class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *args):
        return None


# 直连机器人，不把登录信息或固件送到代理或重定向地址。
OPENER = urllib.request.build_opener(urllib.request.ProxyHandler({}), NoRedirect())


class RobotError(Exception):
    pass


def api(host, user, password, path, method="GET", payload=None, raw=None, timeout=6, extra_headers=None):
    """调用机器人 HTTP API；返回解析后的 JSON dict。"""
    url = "http://%s%s" % (host, path)
    data = None
    headers = dict(extra_headers or {})
    if raw is not None:
        data = raw
        headers["Content-Type"] = "application/octet-stream"
    elif payload is not None:
        data = json.dumps(payload).encode("utf-8")
        headers["Content-Type"] = "application/json"
    if user:
        token = base64.b64encode(("%s:%s" % (user, password)).encode("utf-8")).decode("ascii")
        headers["Authorization"] = "Basic " + token

    req = urllib.request.Request(url, data=data, headers=headers, method=method)
    try:
        with OPENER.open(req, timeout=timeout) as resp:
            body = resp.read().decode("utf-8", "replace").strip()
            return json.loads(body) if body else {}
    except urllib.error.HTTPError as e:
        with e:
            detail = e.read().decode("utf-8", "replace").strip()
        raise RobotError("HTTP %d %s -> %s: %s" % (e.code, method, path, detail))
    except Exception as e:
        raise RobotError("连接失败 %s: %s" % (url, e)) from e


def require_board(status, board):
    try:
        check_board(status, board)
    except RuntimeError as exc:
        raise RobotError(str(exc)) from exc


def upload_boot(host, user, password, image, target, boot_id, board="robot"):
    """先比对本次 BOOT 启动标识，再发送认证信息与固件。"""
    health = api(host, None, None, "/api/health")
    require_board(health, board)
    if (not boot_id or not health.get("ok") or health.get("role") != "boot"
            or health.get("boot_id") != boot_id):
        raise RobotError("局域网地址与本次 BOOT 不符，请重新查询 IP")
    status = api(host, user, password, "/api/status")
    require_board(status, board)
    if target is None:
        target = status.get("target")
    if (status.get("role") != "boot" or status.get("running") != "factory"
            or status.get("lan_ota") != 1 or status.get("boot_id") != boot_id
            or target not in OFFSETS[board] or status.get("target") != target
            or (("offset" in status or board == "camera") and status.get("offset") != OFFSETS[board][target])):
        raise RobotError("BOOT 版本、启动标识或目标分区不符")
    try:
        result = api(host, user, password, "/api/flash", method="POST", raw=image,
                     extra_headers={"X-Robot-Boot": boot_id}, timeout=180)
    except RobotError as exc:
        cause = exc.__cause__
        if isinstance(cause, urllib.error.URLError):
            cause = cause.reason
        if not isinstance(cause, (TimeoutError, ConnectionResetError, ConnectionAbortedError,
                                  BrokenPipeError)):
            raise
        # 设备可能已写入且正在重启。两个调用方都必须继续按目标槽及镜像摘要验收。
        print(f"[flash] 上传连接中断或超时（{cause}），不重传，等待 APP 回读校验", flush=True)
        return {"target": target, "unconfirmed": True}
    if (not result.get("ok") or not result.get("reboot")
            or result.get("target") != target or result.get("bytes") != len(image)):
        raise RobotError(f"固件写入结果不符，请检查设备状态 {result}")
    return result


def probe(host, user, password):
    """探测当前运行的是 APP 还是 BOOT。"""
    try:
        st = api(host, None, None, "/api/status", timeout=3)
        if st.get("role") == "app":
            return "app", st
    except RobotError:
        pass
    try:
        st = api(host, None, None, "/api/health", timeout=2)
        if st.get("role") == "boot":
            return "boot", st
    except RobotError:
        pass
    raise RobotError("无法连接机器人 %s（请检查供电/路由器/静态 IP）" % host)


def wait_for(host, user, password, role, timeout=45, interval=0.8):
    deadline = time.time() + timeout
    last_err = None
    while time.time() < deadline:
        try:
            cur, st = probe(host, user, password)
            if cur == role:
                return st
        except RobotError as e:
            last_err = e
        time.sleep(interval)
    raise RobotError("等待 %s 上线超时（%ds）：%s" % (role, timeout, last_err))


def build_app():
    """用 PlatformIO 编译 app 工程，返回 firmware.bin 路径。"""
    app_dir = os.path.join(ROOT, "app")
    cmd = ["pio", "run", "-e", "esp32s3", "-d", app_dir]
    print("[build] " + " ".join(cmd), flush=True)
    subprocess.run(cmd, check=True)
    fw = os.path.join(app_dir, ".pio", "build", "esp32s3", "firmware.bin")
    if not os.path.isfile(fw):
        raise RobotError("未找到编译产物: " + fw)
    return fw


def flash(host, user, password, firmware_path, board="robot"):
    """全自动固件升级：进 BOOT -> 裸二进制上传 -> 等待 APP 上线 -> 校验分区。"""
    if not os.path.isfile(firmware_path):
        raise RobotError("固件不存在: " + firmware_path)
    try:
        raw = read_image(firmware_path, board)
    except ValueError as exc:
        raise RobotError(str(exc)) from exc
    if b'"maintenance":true' in raw:
        raise RobotError("维护版关闭 Wi-Fi，请用 ble_loop.py flash --transport wifi 通过蓝牙做重启校验")
    size = len(raw)
    cur, st = probe(host, user, password)
    require_board(st, board)
    print("[flash] 当前角色=%s, 固件=%s (%d bytes)" % (cur, os.path.basename(firmware_path), size), flush=True)

    if cur == "app":
        before_slot = st.get("running")
        if before_slot not in ("ota_0", "ota_1"):
            raise RobotError("APP 运行分区未知，停止升级")
        response = api(host, user, password, "/api/ota/enter", method="POST")
        if not response.get("ok") or not response.get("reboot"):
            raise RobotError("APP 未确认重启进入 BOOT")
        st = wait_for(host, user, password, "boot", timeout=25)
        print("[flash] BOOT 已上线: %s" % st, flush=True)
    else:
        before_slot = None

    target = {"ota_0": "ota_1", "ota_1": "ota_0"}.get(before_slot)
    res = upload_boot(host, user, password, raw, target, st.get("boot_id"), board)
    print("[flash] 写入结果: %s" % res, flush=True)

    app_st = wait_for(host, user, password, "app", timeout=40)
    try:
        verify_app(app_st, res["target"], raw, board)
    except RuntimeError as exc:
        raise RobotError(str(exc)) from exc
    print("[flash] APP 已上线: running=%s build=%s" % (app_st.get("running"), app_st.get("build")), flush=True)
    return {
        "ok": True,
        "before_slot": before_slot,
        "target_slot": res.get("target"),
        "running_after": app_st.get("running"),
        "bytes": size,
        "build": app_st.get("build"),
    }


def sample(host, user, password, seconds=3.0, interval=0.15):
    """采集一段时间遥测数据。"""
    out = []
    end = time.time() + seconds
    while time.time() < end:
        try:
            out.append(api(host, user, password, "/api/telemetry", timeout=2))
        except RobotError as e:
            print("[sample] 采样失败: %s" % e, flush=True)
        time.sleep(interval)
    return out


def metrics(samples):
    """把遥测样本归纳成可比较的稳定性指标（score 越小越稳）。"""
    if any(s.get("balancing") is False or "angle" not in s for s in samples):
        return {"n": len(samples), "score": 1e9, "error": "未持续处于平衡状态"}
    if len(samples) < 5:
        return {"n": len(samples), "score": 1e9, "error": "样本不足"}
    angles = [float(s.get("angle", 0)) for s in samples]
    zeros = [float(s.get("angle_zeropoint", 0)) for s in samples]
    errs = [a - z for a, z in zip(angles, zeros)]
    us = [abs(float(s.get("lqr_u", 0))) for s in samples]
    rms = math.sqrt(sum(e * e for e in errs) / len(errs))
    mean_abs = sum(abs(e) for e in errs) / len(errs)
    max_abs = max(abs(e) for e in errs)
    std = statistics.pstdev(angles)
    sat = sum(1 for u in us if u >= 7.9) / len(us)
    score = rms + 5.0 * sat + 0.1 * std
    return {
        "n": len(samples),
        "mean_abs_error": round(mean_abs, 4),
        "rms_error": round(rms, 4),
        "max_abs_error": round(max_abs, 4),
        "std_angle": round(std, 4),
        "mean_abs_lqr_u": round(sum(us) / len(us), 4),
        "saturate_ratio": round(sat, 4),
        "score": round(score, 4),
    }


def get_config_path(cfg, key):
    """从完整配置 dict 读取 'low_p[0]' 形式的值。"""
    name, idx = key.split("[")
    return float(cfg[name][int(idx.rstrip("]"))])


def set_config_path(cfg, key, value):
    name, idx = key.split("[")
    cfg[name][int(idx.rstrip("]"))] = value


def tune(host, user, password, seconds=3.0, rounds=3, step=0.1,
         keys=None, armed=False, persist=False, target_score=0.5):
    """坐标下降式在线试参：每次只扰动一个参数，保留使稳定性指标变优的改动。"""
    keys = keys or DEFAULT_TUNE_KEYS
    cfg = api(host, user, password, "/api/config")
    base = metrics(sample(host, user, password, seconds))
    if "error" in base:
        raise RobotError(base["error"] + "，停止试参")
    best_cfg, best = json.loads(json.dumps(cfg)), base
    print("[tune] 基线: %s | armed=%s" % (base, armed), flush=True)
    history = [{"round": 0, "metrics": base, "config": best_cfg}]

    if not armed:
        print("[tune] dry-run 模式：未下发任何参数。加 --armed 才会在线试参。", flush=True)
        return {"ok": True, "dry_run": True, "baseline": base, "history": history}

    def apply_and_measure(candidate, tag):
        api(host, user, password, "/api/config", method="POST", payload=candidate)
        time.sleep(0.6)
        m = metrics(sample(host, user, password, seconds))
        if "error" in m:
            api(host, user, password, "/api/config", method="POST", payload=best_cfg)
            raise RobotError(m["error"] + "，已恢复试参前的配置")
        print("[tune] %s -> score=%s (best=%s) %s" % (tag, m.get("score"), best.get("score"), m), flush=True)
        return m

    stop = False
    for r in range(1, rounds + 1):
        improved = False
        for key in keys:
            cur = get_config_path(best_cfg, key)
            for direction in (1.0 - step, 1.0 + step):
                cand = json.loads(json.dumps(best_cfg))
                val = cur * direction
                # 限制在经验安全范围，避免把增益调到发散
                if key.endswith("[0]") or key.endswith("[1]"):
                    val = max(0.01, min(20.0, val))
                else:
                    val = max(0.0, min(10.0, val))
                if abs(val - cur) < 1e-4:
                    continue
                set_config_path(cand, key, round(val, 4))
                m = apply_and_measure(cand, "r%d %s x%.2f" % (r, key, direction))
                if m["score"] < best["score"] * 0.98:
                    best, best_cfg, improved = m, cand, True
                    print("[tune] 采纳 %s = %.4f" % (key, val), flush=True)
                else:
                    api(host, user, password, "/api/config", method="POST", payload=best_cfg)
        history.append({"round": r, "metrics": best, "config": best_cfg})
        print("[tune] 第 %d 轮结束，最优 score=%s" % (r, best.get("score")), flush=True)
        if best["score"] <= target_score or not improved:
            stop = True
            break

    if persist:
        final = json.loads(json.dumps(best_cfg))
        final["persist"] = True
        api(host, user, password, "/api/config", method="POST", payload=final)
        print("[tune] 已固化最优参数到 NVS", flush=True)

    return {"ok": True, "dry_run": False, "persisted": persist,
            "baseline": base, "best": best, "best_config": best_cfg, "history": history}


def wait_for_balance(host, user, password, timeout=90):
    """升级后等待现场扶正，不发送启动或运动指令。"""
    deadline = time.monotonic() + timeout
    print("[loop] 等待校准完成后现场扶正，低电或超时将停止试参", flush=True)
    while time.monotonic() < deadline:
        status = api(host, user, password, "/api/status")
        if status.get("battery_flag") == 3 or status.get("maintenance"):
            raise RobotError("低电或维护模式，停止试参")
        if status.get("role") != "app":
            raise RobotError("APP 状态不可用，停止试参")
        if status.get("robot_ready") and status.get("balancing", True):
            return
        time.sleep(0.5)
    raise RobotError("等待平衡超时，停止试参")


def run_loop(host, user, password, firmware, rounds, seconds, armed, persist, build):
    """连续闭环：编译 -> 升级 -> 评估 -> 调参 -> 固化，逐轮记录。"""
    logs = []
    for r in range(1, rounds + 1):
        print("\n===== 闭环轮次 %d/%d =====" % (r, rounds), flush=True)
        entry = {"round": r, "time": time.strftime("%Y-%m-%d %H:%M:%S")}
        fw = build_app() if build else firmware
        if fw:
            entry["flash"] = flash(host, user, password, fw)
            wait_for_balance(host, user, password)
        entry["metrics_before"] = metrics(sample(host, user, password, seconds))
        entry["tune"] = tune(host, user, password, seconds=seconds, rounds=2,
                             armed=armed, persist=(persist and r == rounds))
        entry["metrics_after"] = metrics(sample(host, user, password, seconds))
        logs.append(entry)
        print("[loop] 轮次 %d 完成: before=%s after=%s" %
              (r, entry["metrics_before"].get("score"), entry["metrics_after"].get("score")), flush=True)
        if entry["metrics_after"].get("score", float("inf")) <= 0.5:
            print("[loop] 已达到稳定目标，提前结束", flush=True)
            break

    os.makedirs(LOG_DIR, exist_ok=True)
    path = os.path.join(LOG_DIR, "loop_%s.json" % time.strftime("%Y%m%d_%H%M%S"))
    with open(path, "w", encoding="utf-8") as f:
        json.dump(logs, f, ensure_ascii=False, indent=2)
    print("[loop] 日志: %s" % path, flush=True)
    return logs


def main():
    p = argparse.ArgumentParser(description="轮腿机器人局域网自动闭环调试")
    p.add_argument("--board", choices=NAMES, default="robot")
    p.add_argument("--host")
    p.add_argument("--user", default=DEFAULT_USER)
    p.add_argument("--pass", dest="password", default=DEFAULT_PASS)
    sub = p.add_subparsers(dest="cmd", required=True)

    sub.add_parser("probe", help="探测设备角色")
    sub.add_parser("status", help="查看 APP 状态")
    sub.add_parser("config", help="查看完整参数 JSON")

    t = sub.add_parser("telemetry", help="采集遥测并输出统计")
    t.add_argument("--seconds", type=float, default=3.0)
    t.add_argument("--raw", action="store_true", help="输出逐条原始样本")

    f = sub.add_parser("flash", help="自动进 BOOT 并推送固件")
    f.add_argument("--firmware", required=True)
    f.add_argument("--build", action="store_true", help="先编译 app 工程")

    tn = sub.add_parser("tune", help="自动在线试调 PID 参数")
    tn.add_argument("--seconds", type=float, default=3.0)
    tn.add_argument("--rounds", type=int, default=3)
    tn.add_argument("--step", type=float, default=0.1)
    tn.add_argument("--keys", nargs="*", default=None)
    tn.add_argument("--armed", action="store_true", help="允许下发试参（默认 dry-run）")
    tn.add_argument("--persist", action="store_true", help="固化最优参数到 NVS")

    lp = sub.add_parser("loop", help="连续固件更新 + 参数调试闭环")
    lp.add_argument("--firmware", default=None)
    lp.add_argument("--build", action="store_true")
    lp.add_argument("--rounds", type=int, default=2)
    lp.add_argument("--seconds", type=float, default=3.0)
    lp.add_argument("--armed", action="store_true")
    lp.add_argument("--persist", action="store_true")

    sub.add_parser("rollback", help="在 BOOT 中回滚上一可用槽位")

    a = p.parse_args()
    default = "wheelcam.local" if a.board == "camera" else DEFAULT_HOST
    a.host = endpoint(a.host or default, a.board)
    if a.board == "camera" and (a.cmd not in ("probe", "status", "flash", "rollback") or getattr(a, "build", False)):
        p.error("摄像头请用 build_ota.py camera_app 编译，只支持 probe/status/flash/rollback")
    try:
        if a.cmd == "probe":
            role, st = probe(a.host, a.user, a.password)
            require_board(st, a.board)
            print(json.dumps({"role": role, "status": st}, ensure_ascii=False, indent=2))
        elif a.cmd == "status":
            st = api(a.host, a.user, a.password, "/api/status")
            require_board(st, a.board)
            print(json.dumps(st, ensure_ascii=False, indent=2))
        elif a.cmd == "config":
            print(json.dumps(api(a.host, a.user, a.password, "/api/config"), ensure_ascii=False, indent=2))
        elif a.cmd == "telemetry":
            data = sample(a.host, a.user, a.password, a.seconds)
            print(json.dumps({"raw": data} if a.raw else metrics(data), ensure_ascii=False, indent=2))
        elif a.cmd == "flash":
            fw = build_app() if a.build else a.firmware
            print(json.dumps(flash(a.host, a.user, a.password, fw, a.board), ensure_ascii=False, indent=2))
        elif a.cmd == "tune":
            print(json.dumps(tune(a.host, a.user, a.password, a.seconds, a.rounds, a.step,
                                  a.keys, a.armed, a.persist), ensure_ascii=False, indent=2))
        elif a.cmd == "loop":
            run_loop(a.host, a.user, a.password, a.firmware, a.rounds, a.seconds,
                     a.armed, a.persist, a.build)
        elif a.cmd == "rollback":
            role, st = probe(a.host, a.user, a.password)
            require_board(st, a.board)
            if role == "app":
                api(a.host, a.user, a.password, "/api/ota/enter", method="POST")
                require_board(wait_for(a.host, a.user, a.password, "boot", timeout=25), a.board)
            print(json.dumps(api(a.host, a.user, a.password, "/api/rollback", method="POST"),
                             ensure_ascii=False, indent=2))
    except RobotError as e:
        print("ERROR: %s" % e, file=sys.stderr)
        sys.exit(1)
    except KeyboardInterrupt:
        print("\n已中断", file=sys.stderr)
        sys.exit(130)


if __name__ == "__main__":
    main()
