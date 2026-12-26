"""Build the ESP32-S3 OTA sketches using the local Arduino CLI installation."""
import argparse
import hashlib
from pathlib import Path
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[1]
FQBN = ("esp32:esp32:esp32s3:CDCOnBoot=cdc,FlashMode=dio,FlashSize=8M,"
        "PartitionScheme=default_8MB,PSRAM=disabled")


def build(target, toolchain):
    sketch = "boot" if target == "boot" else "app"
    output = ROOT / "build" / target
    for filename in ("ble_ota.cpp", "ble_ota.h", "ble_proto.c", "ble_proto.h"):
        if (ROOT / "ble" / filename).read_bytes() != (ROOT / sketch / filename).read_bytes():
            raise ValueError(f"{sketch}/{filename} differs from ble/{filename}")
    for filename in ("ota_common.cpp", "ota_common.h"):
        if (ROOT / "boot" / filename).read_bytes() != (ROOT / "app" / filename).read_bytes():
            raise ValueError(f"boot/{filename} differs from app/{filename}")
    if (ROOT / "partitions.csv").read_bytes() != (ROOT / sketch / "partitions.csv").read_bytes():
        raise ValueError(f"{sketch}/partitions.csv differs from the shared layout")
    cmd = [toolchain / "arduino-cli/arduino-cli.exe", "--config-file",
           toolchain / "arduino-cli.yaml", "compile", "--fqbn", FQBN,
           "--build-path", output, "--output-dir", output / "out"]
    if target == "app_maintenance":
        cmd.extend(["--build-property", "compiler.cpp.extra_flags=-DROBOT_OTA_MAINTENANCE"])
    subprocess.run([*cmd, sketch], cwd=ROOT, check=True)
    artifact = output / "out" / f"{sketch}.ino.bin"
    image = artifact.read_bytes()
    limit = 0x200000 if sketch == "boot" else 0x220000
    if len(image) > limit or hashlib.sha256(image[:-32]).digest() != image[-32:]:
        raise ValueError(f"Image exceeds slot size or has an invalid digest: {artifact}")
    dest = ROOT / "firmware" / f"{target}.bin"
    dest.parent.mkdir(exist_ok=True)
    shutil.copyfile(artifact, dest)
    if sketch == "boot":
        for component in ("bootloader", "partitions"):
            shutil.copyfile(output / "out" / f"boot.ino.{component}.bin",
                            dest.parent / f"{component}.bin")
    print(f"{dest}  {len(image)} bytes  image SHA-256 {image[-32:].hex()}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("target", choices=["boot", "app", "app_maintenance"])
    parser.add_argument("--toolchain", type=Path, default=Path("D:/toolchain"))
    args = parser.parse_args()
    build(args.target, args.toolchain.resolve())
