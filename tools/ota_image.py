"""BLE 和 HTTP 升级共用的双目标 APP 镜像检查。"""
import hashlib
from pathlib import Path


# 旧版主板没有 board/port 字段，兼容仅限主板。
NAMES = {"robot": "ZHX_TEC", "camera": "ZHX_CAM"}
PORTS = {"robot": 80, "camera": 8081}
OFFSETS = {"robot": {"ota_0": 0x210000, "ota_1": 0x430000},
           "camera": {"ota_0": 0x160000, "ota_1": 0x2b0000}}


def check_board(status, board):
    if (status.get("board", "robot") != board or
            status.get("port", 80) != PORTS[board]):
        raise RuntimeError(f"设备目标或端口不匹配，预期 {board}:{PORTS[board]}")


def endpoint(host, board):
    if ":" in host:
        return host
    return host if board == "robot" else f"{host}:{PORTS[board]}"


def read_image(path, board="robot"):
    image = Path(path).read_bytes()
    camera = board == "camera"
    chip = 0 if camera else 9
    limit = 0x150000 if camera else 0x220000
    if (not 288 <= len(image) <= limit or image[0] != 0xE9
            or int.from_bytes(image[12:14], "little") != chip or image[32:36] != b"\x32\x54\xcd\xab"
            or image[23] != 1 or hashlib.sha256(image[:-32]).digest() != image[-32:]):
        raise ValueError(f"{board} APP 芯片、大小或 SHA-256 不匹配，不能使用合并镜像")
    if camera and b'"board":"camera","port":8081,"role":"app"' not in image:
        raise ValueError("缺少摄像头 APP 标识")
    if b'"ota_proto":2,"flash_mode":"dio"' not in image:
        raise ValueError("缺少 APP 的 BLE OTA v2 标识，请勿刷入 BOOT 或旧 APP")
    return image


def verify_app(status, target, image, board="robot"):
    check_board(status, board)
    if (status.get("role") != "app" or status.get("ota_proto") != 2
            or status.get("running") != target or status.get("next_boot") != target
            or status.get("sha256") != image[-32:].hex()):
        raise RuntimeError(f"重启后 APP 分区或镜像不符，预期 {target}，实际 {status}")
