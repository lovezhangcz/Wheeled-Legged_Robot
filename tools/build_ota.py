"""Build the robot and ESP32-CAM OTA sketches using the local Arduino CLI installation."""
import argparse
import hashlib
from pathlib import Path
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[1]
FQBN = ("esp32:esp32:esp32s3:CDCOnBoot=cdc,FlashMode=dio,FlashSize=8M,"
        "PartitionScheme=default_8MB,PSRAM=disabled")


CAM_FQBN = "esp32:esp32:esp32cam:FlashMode=dio,FlashFreq=40,PartitionScheme=huge_app"


def stage_camera(sketch):
    """Arduino CLI 要求分区表及共用源码位于 sketch 目录，单独组装，避免覆盖主板。"""
    stage = ROOT / "build" / "camera_src" / sketch
    stage.mkdir(exist_ok=True, parents=True)
    files = [ROOT / "camera/partitions.csv", ROOT / "boot/ota_common.cpp", ROOT / "boot/ota_common.h"]
    files += [ROOT / "ble" / f for f in ("ble_ota.cpp", "ble_ota.h", "ble_proto.c", "ble_proto.h")]
    if sketch == "boot":
        files += [ROOT / "boot" / f for f in ("boot.ino", "boot_flash.cpp", "boot_flash.h")]
    else:
        files += [ROOT / "camera" / f for f in ("camera.ino", "preview.h", "audio_io.h", "audio_io.cpp")]
    for src in files:
        dest = stage / src.name
        if not dest.exists() or src.read_bytes() != dest.read_bytes():
            shutil.copyfile(src, dest)
    return stage


def build(target, toolchain):
    camera = target.startswith("camera_")
    sketch = "boot" if target in ("camera_boot", "boot") else ("camera" if camera else "app")
    source = stage_camera(sketch) if camera else ROOT / sketch
    output = ROOT / "build" / target
    for filename in ("ble_ota.cpp", "ble_ota.h", "ble_proto.c", "ble_proto.h"):
        if (ROOT / "ble" / filename).read_bytes() != (source / filename).read_bytes():
            raise ValueError(f"{sketch}/{filename} differs from ble/{filename}")
    for filename in ("ota_common.cpp", "ota_common.h"):
        if (ROOT / "boot" / filename).read_bytes() != (ROOT / "app" / filename).read_bytes():
            raise ValueError(f"boot/{filename} differs from app/{filename}")
    if not camera and (ROOT / "partitions.csv").read_bytes() != (source / "partitions.csv").read_bytes():
        raise ValueError(f"{sketch}/partitions.csv differs from the shared layout")
    cmd = [toolchain / "arduino-cli/arduino-cli.exe", "--config-file",
           toolchain / "arduino-cli.yaml", "compile", "--fqbn", CAM_FQBN if camera else FQBN,
           "--build-path", output, "--output-dir", output / "out"]
    if target == "app_maintenance":
        cmd.extend(["--build-property", "compiler.cpp.extra_flags=-DROBOT_OTA_MAINTENANCE"])
    if camera:
        cmd.extend(["--build-property", "compiler.cpp.extra_flags=-DOTA_CAMERA"])
    subprocess.run([*cmd, source], cwd=ROOT, check=True)
    artifact = output / "out" / f"{sketch}.ino.bin"
    image = artifact.read_bytes()
    limit = 0x200000 if sketch == "boot" else 0x220000
    if camera:
        limit = 0x140000 if sketch == "boot" else 0x150000
    if camera and (output / "partitions.csv").read_bytes() != (source / "partitions.csv").read_bytes():
        raise ValueError("Camera partition table mismatch")
    if (len(image) > limit or hashlib.sha256(image[:-32]).digest() != image[-32:]
            or int.from_bytes(image[12:14], "little") != (0 if camera else 9)
            or (b'"ota_proto":2,"flash_mode":"dio"' in image) != (sketch != "boot")):
        raise ValueError(f"Image exceeds slot size or has an invalid digest: {artifact}")
    dest = ROOT / "firmware" / f"{target}.bin"
    if camera:
        dest = dest.parent / "camera" / f"{target.removeprefix('camera_')}.bin"
    dest.parent.mkdir(exist_ok=True, parents=True)
    shutil.copyfile(artifact, dest)
    if sketch == "boot":
        for component in ("bootloader", "partitions"):
            shutil.copyfile(output / "out" / f"boot.ino.{component}.bin",
                            dest.parent / f"{component}.bin")
    print(f"{dest}  {len(image)} bytes  image SHA-256 {image[-32:].hex()}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("target", choices=["boot", "app", "app_maintenance", "camera_boot", "camera_app"])
    parser.add_argument("--toolchain", type=Path, default=Path("D:/toolchain"))
    args = parser.parse_args()
    build(args.target, args.toolchain.resolve())
