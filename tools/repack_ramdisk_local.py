#!/usr/bin/env python3
"""
Repack hmos-stage0-boot.img locally on Windows in <1 second by reusing the
already-compiled 4.19 Image and ARM64 static busybox from the previous boot.img,
replacing only /init with the updated ramdisk/init.
"""

import gzip
import io
import os
import struct
import subprocess
import sys


def parse_cpio_newc(data: bytes):
    """Return list of (name, mode, body) from newc cpio archive."""
    entries = []
    pos = 0
    while pos + 110 <= len(data):
        if data[pos : pos + 6] != b"070701":
            raise ValueError(f"Bad cpio magic at {pos}: {data[pos:pos+6]!r}")
        mode = int(data[pos + 14 : pos + 22], 16)
        filesize = int(data[pos + 54 : pos + 62], 16)
        namesize = int(data[pos + 94 : pos + 102], 16)
        name_start = pos + 110
        name = data[name_start : name_start + namesize - 1].decode("utf-8", "ignore")
        body_start = (name_start + namesize + 3) & ~3
        body = data[body_start : body_start + filesize]
        pos = (body_start + filesize + 3) & ~3
        if name == "TRAILER!!!":
            break
        entries.append((name, mode, body))
    return entries


def build_cpio_newc(entries):
    out = bytearray()
    ino = 1
    for name, mode, body in entries:
        nb = name.encode("utf-8") + b"\x00"
        nlink = 2 if (mode & 0o170000) == 0o040000 else 1
        hdr = (
            f"070701{ino:08x}{mode:08x}0000000000000000{nlink:08x}00000000"
            f"{len(body):08x}00000000000000000000000000000000{len(nb):08x}00000000"
        ).encode("ascii")
        out.extend(hdr)
        out.extend(nb)
        while len(out) % 4:
            out.append(0)
        out.extend(body)
        while len(out) % 4:
            out.append(0)
        ino += 1
    # TRAILER!!!
    tb = b"TRAILER!!!\x00"
    hdr = (
        f"070701000000000000000000000000000000000000000100000000"
        f"0000000000000000000000000000000000000000{len(tb):08x}00000000"
    ).encode("ascii")
    assert len(hdr) == 110, f"Bad trailer hdr len: {len(hdr)}"
    out.extend(hdr)
    out.extend(tb)
    while len(out) % 4:
        out.append(0)
    return bytes(out)


def main():
    base_dir = r"c:\Users\heqin\Desktop\12xios\psyche-hmos"
    old_boot = os.path.join(base_dir, "release", "hmos-stage0-boot.img")
    kernel_img = os.path.join(base_dir, "release", "Image")
    init_src = os.path.join(base_dir, "ramdisk", "init")
    out_ramdisk = os.path.join(base_dir, "release", "ramdisk-v2.cpio.gz")
    out_boot = os.path.join(base_dir, "release", "hmos-stage0-boot-v2.img")

    boot_data = open(old_boot, "rb").read()
    magic, ksize, rsize = struct.unpack_from("<8sII", boot_data, 0)
    assert magic == b"ANDROID!", f"Bad boot magic: {magic}"
    k_aligned = (ksize + 4095) & ~4095
    rd_off = 4096 + k_aligned
    old_rd_gz = boot_data[rd_off : rd_off + rsize]
    old_cpio = gzip.decompress(old_rd_gz)
    entries = parse_cpio_newc(old_cpio)

    new_init = open(init_src, "rb").read().replace(b"\r\n", b"\n")
    new_entries = []
    replaced = False
    for name, mode, body in entries:
        if name in ("init", "./init"):
            new_entries.append((name, 0o100755, new_init))
            replaced = True
        else:
            new_entries.append((name, mode, body))
    if not replaced:
        new_entries.append(("init", 0o100755, new_init))

    new_cpio = build_cpio_newc(new_entries)
    with gzip.open(out_ramdisk, "wb", compresslevel=9) as f:
        f.write(new_cpio)

    subprocess.check_call([
        sys.executable,
        os.path.join(base_dir, "tools", "mkbootimg_v3.py"),
        "--os_version", "14.0.0",
        "--os_patch_level", "2026-01",
        "--kernel", kernel_img,
        "--ramdisk", out_ramdisk,
        "--cmdline", "console=ttyMSM0,115200n8 androidboot.hardware=qcom androidboot.usbcontroller=a600000.dwc3 loop.max_part=7 printk.always_kmsg_dump=1",
        "-o", out_boot,
    ])


if __name__ == "__main__":
    main()
