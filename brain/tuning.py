"""Configuration contract for the controller in app/ota_api.cpp."""
from copy import deepcopy
import math

from tools.ota_image import check_board
from tools.robot_loop import api, DEFAULT_USER, DEFAULT_PASS

# Conservative desktop input limits, not guarantees of closed-loop stability.
# Each PID vector also contains an unused seventh coefficient. Preserve it.
AXES = ("俯仰角", "俯仰角速度", "轮角", "轮速", "偏航角", "偏航角速度")
HEIGHTS = {"low": "低腿", "high": "高腿"}
SCALARS = {
    "angle_zero_low": ("低腿零点 (°)", -10, 10),
    "angle_zero_high": ("高腿零点 (°)", -10, 10),
    "speed_low": ("低速倍率", 0.1, 3),
    "speed_high": ("高速倍率", 0.1, 3),
    "deadzone": ("摇杆死区", 1, 100),
    "joy_y_scale": ("前后缩放", 0.5, 1.5),
    "joy_x_scale": ("转向缩放", 0.1, 3),
    "spin_ratio": ("自转倍率", 0, 5),
    "rc0t1_low": ("低腿低速 · 起步", 0.001, 1),
    "rc1t0_low": ("低腿低速 · 回中", 0.001, 1),
    "rc0t1_high": ("低腿高速 · 起步", 0.001, 1),
    "rc1t0_high": ("低腿高速 · 回中", 0.001, 1),
    "rc_high_0t1": ("高腿 · 起步", 0.001, 1),
    "rc_high_1t0": ("高腿 · 回中", 0.001, 1),
}
INTEGER = {"deadzone", "spin_ratio"}
PID = {f"{height}_{term}": f"{name} {term.upper()}" for height, name in HEIGHTS.items() for term in "pid"}


def validate(config):
    for key in (*SCALARS, *PID, "servo_l_init", "servo_r_init", "peek_angle_l", "peek_angle_r"):
        values = config.get(key) if key in PID else [config.get(key)]
        if (not isinstance(values, list) or len(values) != (7 if key in PID else 1)
                or any(type(v) not in (int, float) or not math.isfinite(v) for v in values)):
            raise ValueError(f"主板参数 {key} 格式不符，请检查固件")


def differences(base, target):
    validate(base)
    validate(target)
    changes, descriptions = {}, []
    for key, (title, low, high) in SCALARS.items():
        old, new = base[key], target[key]
        if old == new:
            continue
        if not low <= new <= high or (key in INTEGER and int(new) != new) or round(new, 3) != new:
            raise ValueError(f"{title} 输入范围为 {low} 至 {high}，最多三位小数")
        changes[key] = int(new) if key in INTEGER else new
        descriptions.append(f"{title}    {old:g} → {new:g}")
    # The firmware scales the raw Y axis BEFORE subtracting the stick center.
    if {"joy_y_scale", "deadzone"} & changes.keys():
        if abs(int(127 * target["joy_y_scale"]) - 127) >= target["deadzone"]:
            raise ValueError("前后缩放会使回中值落到死区边缘或外侧，请将缩放调回接近 1")
    for key, name in PID.items():
        if base[key][6] != target[key][6]:
            raise ValueError("不能更改保留的第七项")
        for i, axis in enumerate(AXES):
            old, new = base[key][i], target[key][i]
            if new != old:
                if not 0 <= new <= 2 or round(new, 3) != new:
                    raise ValueError(f"{name} {axis} 的输入范围为 0 至 2，最多三位小数")
                changes[key] = list(target[key])
                descriptions.append(f"{name} · {axis}    {old:g} → {new:g}")
    return changes, descriptions


def inhibit(s):
    if s.get("role") != "app" or not s.get("robot_ready") or s.get("maintenance"):
        return "等待主板应用就绪"
    if s.get("balancing") is not False or s.get("monitor_mode") is not False:
        return "请先退出平衡和监测模式"
    if s.get("battery_flag") not in (1, 2):
        return "电量低或未知"
    if not (10 < abs(s.get("angle", 0)) <= 180 and abs(s.get("speed", 100)) < .5
            and abs(s.get("gyro", 100)) < 5 and abs(s.get("yaw_gyro", 100)) < 5):
        return "请将车身稳固斜靠，保持静止"
    return ""


def read_config(addr):
    config = api(addr, None, None, "/api/config", timeout=4)
    validate(config)
    return config


def apply_config(device, identity, base, target, persist, cancelled):
    addr, sha, generation = identity
    changes, _ = differences(base, target)
    if not changes and not persist:
        raise ValueError("没有需要试调的改动")
    status = api(addr, None, None, "/api/status", timeout=3)
    check_board(status, "robot")
    if not sha or status.get("sha256") != sha or status.get("role") != "app":
        raise RuntimeError("主板身份变化，请重新读取参数")
    if read_config(addr) != base:
        raise RuntimeError("主板参数已变化，请重新读取后再调试")
    sample = api(addr, None, None, "/api/telemetry", timeout=2)
    if not {"angle", "speed", "gyro", "yaw_gyro", "balancing", "t_ms"} <= sample.keys():
        raise RuntimeError("遥测不完整，已取消")
    for state in (status, sample):
        if state.get("balancing") is not False or state.get("battery_flag") not in (1, 2):
            raise RuntimeError("平衡或电量状态已变化，已取消")
    reason = inhibit({**status, **sample})
    if reason:
        raise RuntimeError(reason)
    if device.app() != addr or generation != device.generation or cancelled.is_set():
        raise RuntimeError("连接已变化，已取消")
    expected = deepcopy(base)
    expected.update(changes)
    # POST only changed fields. NVS saves the complete active config, including earlier trials.
    response = api(addr, DEFAULT_USER, DEFAULT_PASS, "/api/config", method="POST",
                   payload={**changes, "persist": persist}, timeout=5)
    if response.get("ok") is not True or response.get("persist") is not persist:
        raise RuntimeError("主板未确认操作，请重新读取")
    actual = read_config(addr)
    if actual != expected:
        raise RuntimeError("主板回读与预期不一致，请重新读取")
    return actual
