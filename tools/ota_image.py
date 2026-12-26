"""BLE 和 HTTP 升级共用的 ESP32-S3 APP 镜像检查。"""
import hashlib
from pathlib import Path


def read_image(path):
    image = Path(path).read_bytes()
    if (not 288 <= len(image) <= 0x220000 or image[0] != 0xE9
            or image[12:14] != b"\x09\x00" or image[32:36] != b"\x32\x54\xcd\xab"
            or image[23] != 1 or hashlib.sha256(image[:-32]).digest() != image[-32:]):
        raise ValueError("需要带有效 SHA-256 的 ESP32-S3 APP 镜像，不能使用合并镜像")
    if b'"ota_proto":2,"flash_mode":"dio"' not in image:
        raise ValueError("缺少 APP 的 BLE OTA v2 标识，请勿刷入 BOOT 或旧 APP")
    return image


def verify_app(status, target, image):
    if (status.get("role") != "app" or status.get("ota_proto") != 2
            or status.get("running") != target or status.get("next_boot") != target
            or status.get("sha256") != image[-32:].hex()):
        raise RuntimeError(f"重启后 APP 分区或镜像不符，预期 {target}，实际 {status}")
