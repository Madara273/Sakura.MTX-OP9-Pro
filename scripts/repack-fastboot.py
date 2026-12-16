#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Replace kernel and DT assets while preserving the installed ROM's ramdisks."""

import argparse
import hashlib
import os
import shutil
import subprocess
import tempfile
from pathlib import Path


def unpack(image, destination):
    output = subprocess.check_output([
        "unpack_bootimg", "--boot_img", str(image), "--out", str(destination),
        "--format", "mkbootimg", "--null",
    ])
    return [os.fsdecode(value) for value in output.split(b"\0")[:-1]]


def replace_argument(arguments, option, value):
    index = arguments.index(option) + 1
    arguments[index] = str(value)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("originals", type=Path, help="Directory with original boot.img and vendor_boot.img")
    parser.add_argument("artifacts", type=Path, help="Directory with Image, dtb.img and dtbo.img")
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    originals = args.originals.resolve()
    artifacts = args.artifacts.resolve()
    args.output = args.output.resolve()
    if args.output in (originals, artifacts):
        parser.error("Output must be separate from the original images and build artifacts")
    for directory, files in ((originals, ("boot.img", "vendor_boot.img")),
                             (artifacts, ("Image", "dtb.img", "dtbo.img"))):
        for name in files:
            if not (directory / name).is_file():
                parser.error(f"Missing {directory / name}")
    args.output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.output) as temporary:
        stage = Path(temporary)
        boot_dir = stage / "boot-original"
        vendor_dir = stage / "vendor-original"
        boot_args = unpack(originals / "boot.img", boot_dir)
        vendor_args = unpack(originals / "vendor_boot.img", vendor_dir)
        if boot_args[boot_args.index("--header_version") + 1] not in ("3", "4"):
            parser.error("This repacker supports the split boot/vendor_boot layout with header v3 or v4")
        replace_argument(boot_args, "--kernel", artifacts / "Image")
        replace_argument(vendor_args, "--dtb", artifacts / "dtb.img")
        subprocess.run(["mkbootimg", *boot_args, "--output", str(stage / "boot.img")], check=True)
        subprocess.run(["mkbootimg", *vendor_args, "--vendor_boot", str(stage / "vendor_boot.img")], check=True)
        boot_check = stage / "boot-check"
        vendor_check = stage / "vendor-check"
        unpack(stage / "boot.img", boot_check)
        unpack(stage / "vendor_boot.img", vendor_check)
        checks = [(boot_check / "kernel", artifacts / "Image"),
                  (boot_check / "ramdisk", boot_dir / "ramdisk"),
                  (vendor_check / "dtb", artifacts / "dtb.img")]
        for original in vendor_dir.glob("vendor_ramdisk*"):
            if original.is_file():
                checks.append((vendor_check / original.name, original))
        for actual, expected in checks:
            if actual.read_bytes() != expected.read_bytes():
                raise RuntimeError(f"Repacked payload differs from {expected.name}")
        shutil.copyfile(artifacts / "dtbo.img", stage / "dtbo.img")
        names = ("boot.img", "vendor_boot.img", "dtbo.img")
        checksums = [
            f"{hashlib.sha256((stage / name).read_bytes()).hexdigest()}  {name}"
            for name in names
        ]
        (stage / "SHA256SUMS").write_text("\n".join(checksums) + "\n")
        for name in (*names, "SHA256SUMS"):
            os.replace(stage / name, args.output / name)
    print(f"Verified fastboot images saved to {args.output.resolve()}")


if __name__ == "__main__":
    main()
