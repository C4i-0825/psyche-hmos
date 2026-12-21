#!/usr/bin/env python3
"""
Minimal, zero-dependency Android Boot Image Header v3 packer.
Matches Xiaomi 12X (psyche) verified boot_a Header v3 format (header_size=1580, page_size=4096).
"""

import argparse
import struct

BOOT_MAGIC = b"ANDROID!"
PAGE_SIZE = 4096
HEADER_SIZE_V3 = 1580


def pad4096(data: bytes) -> bytes:
    rem = len(data) % PAGE_SIZE
    return data if rem == 0 else data + b"\x00" * (PAGE_SIZE - rem)


def encode_os_version(os_version: str, patch_level: str) -> int:
    parts = [int(x) for x in os_version.split(".")]
    while len(parts) < 3:
        parts.append(0)
    a, b, c = parts[:3]
    y, m = [int(x) for x in patch_level.split("-")[:2]]
    os_ver_bits = (a << 14) | (b << 7) | c
    patch_bits = ((y - 2000) << 4) | m
    return (os_ver_bits << 11) | patch_bits


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--kernel", required=True)
    ap.add_argument("--ramdisk", required=True)
    ap.add_argument("--cmdline", default="")
    ap.add_argument("--os_version", default="14.0.0")
    ap.add_argument("--os_patch_level", default="2026-01")
    ap.add_argument("-o", "--output", required=True)
    args = ap.parse_args()

    kernel = open(args.kernel, "rb").read()
    ramdisk = open(args.ramdisk, "rb").read()
    cmdline_bytes = args.cmdline.encode("ascii")
    if len(cmdline_bytes) >= 1536:
        raise ValueError("cmdline exceeds 1535 bytes")
    cmdline_padded = cmdline_bytes + b"\x00" * (1536 - len(cmdline_bytes))

    os_ver = encode_os_version(args.os_version, args.os_patch_level)
    hdr = struct.pack(
        "<8s9I1536s",
        BOOT_MAGIC,
        len(kernel),
        len(ramdisk),
        os_ver,
        HEADER_SIZE_V3,
        0, 0, 0, 0,
        3,  # header_version = 3
        cmdline_padded,
    )
    assert len(hdr) == HEADER_SIZE_V3, f"Bad header size: {len(hdr)}"

    out = pad4096(hdr) + pad4096(kernel) + pad4096(ramdisk)
    with open(args.output, "wb") as f:
        f.write(out)
    print(f"Packed Header v3 boot image: {args.output} ({len(out)} bytes, kernel={len(kernel)}, ramdisk={len(ramdisk)})")


if __name__ == "__main__":
    main()
