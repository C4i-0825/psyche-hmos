#!/usr/bin/env bash
set -euo pipefail

export PATH="/root/clang/bin:/usr/bin:/bin:$PATH"
cd /root/psyche-kernel-419

make -j"$(nproc)" O=out ARCH=arm64 \
  CC="ccache clang" \
  LD=ld.lld \
  AR=llvm-ar \
  NM=llvm-nm \
  OBJCOPY=llvm-objcopy \
  OBJDUMP=llvm-objdump \
  STRIP=llvm-strip \
  CLANG_TRIPLE=aarch64-linux-gnu- \
  CROSS_COMPILE=aarch64-linux-gnu- \
  Image

ls -lh out/arch/arm64/boot/Image

python3 - <<'PY'
import os, shutil, struct, subprocess, sys

repo = "/mnt/c/Users/heqin/Desktop/12xios/psyche-hmos"
src_boot = os.path.join(repo, "release-stage3", "hmos-stage3-dualboot.img")
bak_boot = os.path.join(repo, "release-stage3", "hmos-stage3-dualboot.img.pre-hicar-bak")
out_boot = os.path.join(repo, "release-stage3", "hmos-stage3-dualboot.img")
new_kernel = "/root/psyche-kernel-419/out/arch/arm64/boot/Image"
tmp_rd = "/tmp/dualboot_rd.cpio.gz"

if not os.path.exists(bak_boot):
    shutil.copy2(src_boot, bak_boot)

boot_data = open(src_boot, "rb").read()
magic, ksize, rsize, os_ver, hdr_size = struct.unpack_from("<8sIIII", boot_data, 0)
assert magic == b"ANDROID!", f"Bad magic: {magic}"
hdr_ver = struct.unpack_from("<I", boot_data, 40)[0]
assert hdr_ver == 3, f"Expected v3, got {hdr_ver}"
cmdline = boot_data[44 : 44 + 1536].split(b"\x00", 1)[0].decode("utf-8", "ignore")

k_aligned = (ksize + 4095) & ~4095
rd_off = 4096 + k_aligned
old_rd_gz = boot_data[rd_off : rd_off + rsize]
with open(tmp_rd, "wb") as f:
    f.write(old_rd_gz)

os_v = os_ver >> 11
a = (os_v >> 14) & 0x7F
b = (os_v >> 7) & 0x7F
c = os_v & 0x7F
pl = os_ver & 0x7FF
py = 2000 + (pl >> 4)
pm = pl & 0xF

subprocess.check_call([
    sys.executable,
    os.path.join(repo, "tools", "mkbootimg_v3.py"),
    "--os_version", f"{a}.{b}.{c}",
    "--os_patch_level", f"{py:04d}-{pm:02d}",
    "--kernel", new_kernel,
    "--ramdisk", tmp_rd,
    "--cmdline", cmdline,
    "-o", out_boot,
])
os.remove(tmp_rd)
print(f"Repacked {out_boot} ({os.path.getsize(out_boot)} bytes, old_ksize={ksize}, new_ksize={os.path.getsize(new_kernel)})")
PY
