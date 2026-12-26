#!/usr/bin/env python3
"""
Repack release-stage3/hmos-stage3-boot.img -> release-stage3/hmos-stage3-dualboot.img
Reuses the exact 4.19 kernel and cmdline/header from hmos-stage3-boot.img,
updates /init from ramdisk/init, and injects /bin/psyche_bootmenu.
"""

import gzip
import os
import struct
import subprocess
import sys

from repack_ramdisk_local import build_cpio_newc, parse_cpio_newc


def main():
    base_dir = r"c:\Users\heqin\Desktop\12xios\psyche-hmos"
    src_boot = os.path.join(base_dir, "release-stage3", "hmos-stage3-boot.img")
    out_boot = os.path.join(base_dir, "release-stage3", "hmos-stage3-dualboot.img")
    tmp_kernel = os.path.join(base_dir, "release-stage3", ".tmp_kernel_image")
    tmp_rd = os.path.join(base_dir, "release-stage3", ".tmp_ramdisk_dualboot.cpio.gz")
    init_src = os.path.join(base_dir, "ramdisk", "init")
    menu_bin = os.path.join(base_dir, "ramdisk", "bin", "psyche_bootmenu")

    boot_data = open(src_boot, "rb").read()
    magic, ksize, rsize, os_ver, hdr_size = struct.unpack_from("<8sIIII", boot_data, 0)
    assert magic == b"ANDROID!", f"Bad boot magic: {magic}"
    hdr_ver = struct.unpack_from("<I", boot_data, 40)[0]
    assert hdr_ver == 3, f"Expected boot header v3, got {hdr_ver}"
    cmdline = boot_data[44 : 44 + 1536].split(b"\x00", 1)[0].decode("utf-8", "ignore")

    k_aligned = (ksize + 4095) & ~4095
    kernel_bytes = boot_data[4096 : 4096 + ksize]
    rd_off = 4096 + k_aligned
    old_rd_gz = boot_data[rd_off : rd_off + rsize]
    old_cpio = gzip.decompress(old_rd_gz)
    entries = parse_cpio_newc(old_cpio)

    new_init = open(init_src, "rb").read().replace(b"\r\n", b"\n")
    menu_bytes = open(menu_bin, "rb").read()

    # Check if entries use "./" prefix
    use_dot = any(name.startswith("./") for name, _, _ in entries)
    init_name = "./init" if use_dot else "init"
    menu_name = "./bin/psyche_bootmenu" if use_dot else "bin/psyche_bootmenu"

    new_entries = []
    replaced_init = False
    replaced_menu = False
    for name, mode, body in entries:
        if name in ("init", "./init"):
            new_entries.append((name, 0o100755, new_init))
            replaced_init = True
        elif name in ("bin/psyche_bootmenu", "./bin/psyche_bootmenu"):
            new_entries.append((name, 0o100755, menu_bytes))
            replaced_menu = True
        else:
            new_entries.append((name, mode, body))

    if not replaced_init:
        new_entries.append((init_name, 0o100755, new_init))
    if not replaced_menu:
        new_entries.append((menu_name, 0o100755, menu_bytes))

    new_cpio = build_cpio_newc(new_entries)
    with gzip.open(tmp_rd, "wb", compresslevel=9) as f:
        f.write(new_cpio)
    with open(tmp_kernel, "wb") as f:
        f.write(kernel_bytes)

    os_v = os_ver >> 11
    a = (os_v >> 14) & 0x7F
    b = (os_v >> 7) & 0x7F
    c = os_v & 0x7F
    pl = os_ver & 0x7FF
    py = 2000 + (pl >> 4)
    pm = pl & 0xF

    subprocess.check_call([
        sys.executable,
        os.path.join(base_dir, "tools", "mkbootimg_v3.py"),
        "--os_version", f"{a}.{b}.{c}",
        "--os_patch_level", f"{py:04d}-{pm:02d}",
        "--kernel", tmp_kernel,
        "--ramdisk", tmp_rd,
        "--cmdline", cmdline,
        "-o", out_boot,
    ])
    os.remove(tmp_kernel)
    os.remove(tmp_rd)
    print(f"Built {out_boot} ({os.path.getsize(out_boot)} bytes, cmdline={cmdline!r})")


if __name__ == "__main__":
    main()
