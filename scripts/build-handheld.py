#!/usr/bin/env python3
"""Compile LAFVIN / LCDWiki E32R40T 4.0-inch ESP32-32E TeleRCHandheld firmware and package NVS-preserving images."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import zipfile

HANDHELD_FQBN = "esp32:esp32:esp32:FlashSize=4M,PartitionScheme=default,FlashMode=dio"
TARGETS = [
    ("e32r40t-touch-only", "TeleRCHandheld", HANDHELD_FQBN, "-DENABLE_HW_JOYSTICK=0"),
    ("e32r40t-hw-joystick", "TeleRCHandheld", HANDHELD_FQBN, "-DENABLE_HW_JOYSTICK=1"),
]
# Classic ESP32 (ESP32-WROOM-32E) bootloader resides at 0x1000 (not 0x0 as on ESP32-S3).
# Excluding merged images preserves NVS (saved Wi-Fi credentials, 1m calibration, touch calibration).
OFFSETS = {
    "bootloader": "0x1000",
    "partitions": "0x8000",
    "boot_app0": "0xe000",
    "application": "0x10000",
}


def digest(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def package(root: Path, version: str, commit: str, core_path: Path, readme: Path) -> tuple[Path, dict]:
    members = []
    manifest = {
        "hardware": "LAFVIN / LCDWiki E32R40T 4.0-inch 320x480 ESP32-32E ST7796S + XPT2046",
        "version": version,
        "source_commit": commit,
        "esp32_core": "3.3.2",
        "lovyangfx": "1.2.7",
        "nvs_preserved": True,
        "builds": [],
    }
    boot_app0 = core_path / "tools/partitions/boot_app0.bin"
    if not boot_app0.is_file() or not boot_app0.stat().st_size:
        raise RuntimeError(f"Missing pinned boot_app0 image at {boot_app0}")

    for target, sketch, fqbn, flags in TARGETS:
        directory = root / target
        images = {
            "bootloader": f"{sketch}.ino.bootloader.bin",
            "partitions": f"{sketch}.ino.partitions.bin",
            "boot_app0": "boot_app0.bin",
            "application": f"{sketch}.ino.bin",
        }
        for kind, filename in images.items():
            if kind == "boot_app0":
                continue
            path = directory / filename
            if not path.is_file() or not path.stat().st_size:
                raise RuntimeError(f"Missing {target}/{filename}")
        shutil.copyfile(boot_app0, directory / "boot_app0.bin")

        record = {
            "target": target,
            "sketch": sketch,
            "fqbn": fqbn,
            "extra_flags": flags,
            "flash_command": (
                f"esptool.py --chip esp32 --baud 460800 write_flash -z "
                f"0x1000 {target}/{images['bootloader']} "
                f"0x8000 {target}/{images['partitions']} "
                f"0xe000 {target}/{images['boot_app0']} "
                f"0x10000 {target}/{images['application']}"
            ),
            "images": [],
        }
        for kind, filename in images.items():
            path = directory / filename
            relative = path.relative_to(root).as_posix()
            members.append(path)
            record["images"].append({
                "kind": kind,
                "path": relative,
                "offset": OFFSETS[kind],
                "bytes": path.stat().st_size,
                "sha256": digest(path),
            })
        manifest["builds"].append(record)

    manifest_path = root / "MANIFEST.json"
    manifest_path.write_text(json.dumps(manifest, indent=2) + "\n")
    guide_path = root / "README.md"
    shutil.copyfile(readme, guide_path)
    members.extend([manifest_path, guide_path])

    sums = root / "SHA256SUMS.txt"
    sums.write_text("".join(f"{digest(p)}  {p.relative_to(root).as_posix()}\n" for p in sorted(members)))
    members.append(sums)

    archive = root.parent / f"TeleRCHandheld-E32R40T-v{version}.zip"
    with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED) as bundle:
        for path in sorted(members):
            bundle.write(path, path.relative_to(root).as_posix())
    return archive, manifest


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--version", required=True)
    parser.add_argument("--commit", required=True)
    parser.add_argument("--output", type=Path, default=Path("handheld-build"))
    parser.add_argument("--core-path", type=Path, default=Path.home() / ".arduino15/packages/esp32/hardware/esp32/3.3.2")
    args = parser.parse_args()
    if args.output.exists():
        raise RuntimeError("Use a fresh output directory; stale firmware must not be packaged")
    args.output.mkdir(parents=True)

    for target, sketch, fqbn, flags in TARGETS:
        print(f"Compiling {target}: {fqbn} {flags}", flush=True)
        command = [
            "arduino-cli", "compile",
            "--fqbn", fqbn,
            "--output-dir", str(args.output / target),
            "--build-property", f"compiler.cpp.extra_flags={flags}",
            f"bridge/{sketch}",
        ]
        subprocess.run(command, check=True)

    archive, manifest = package(args.output, args.version, args.commit, args.core_path, Path("bridge/TeleRCHandheld/README.md"))
    print(f"Packaged {archive} ({len(manifest['builds'])} variants)")


if __name__ == "__main__":
    main()
