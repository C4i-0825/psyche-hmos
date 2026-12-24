#!/usr/bin/env bash
set -euo pipefail

REPO=/mnt/c/Users/heqin/Desktop/12xios/psyche-hmos
KSRC=/root/psyche-kernel-419
OUT=/mnt/c/Users/heqin/Desktop/12xios/psyche-hmos/release-stage3

echo "=== [1/5] Installing kernel build deps in WSL2 ==="
DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
  bc ccache cpio kmod libncurses-dev libssl-dev lz4 u-boot-tools xz-utils zip zstd \
  device-tree-compiler gcc-aarch64-linux-gnu binutils-aarch64-linux-gnu \
  gcc-arm-linux-gnueabi binutils-arm-linux-gnueabi file >/dev/null

mkdir -p /root/clang/bin
for t in clang clang++ ld.lld llvm-ar llvm-nm llvm-objcopy llvm-objdump llvm-strip llvm-readelf; do
  if [ -x "/usr/bin/${t}-14" ]; then
    ln -sf "/usr/bin/${t}-14" "/root/clang/bin/${t}"
  elif [ -x "/usr/bin/${t}" ]; then
    ln -sf "/usr/bin/${t}" "/root/clang/bin/${t}"
  fi
done
export PATH="/root/clang/bin:$PATH"
clang --version | head -n 2

echo "=== [2/5] Preparing LineageOS SM8250 4.19 kernel source ==="
if [ ! -d "$KSRC/.git" ]; then
  git clone --depth=1 -b lineage-24.0 \
    https://github.com/LineageOS/android_kernel_xiaomi_sm8250.git "$KSRC"
else
  git -C "$KSRC" checkout -- .
fi

echo "=== [3/5] Applying native HarmonyOS NEXT IPC + oneway sender_pid + EROFS patches ==="
python3 "$REPO/kernel/patches/apply_hmos_ipc_419.py" "$KSRC"

echo "=== [4/5] Configuring and building 4.19 kernel Image on $(nproc) cores ==="
cd "$KSRC"
export ARCH=arm64
export SUBARCH=arm64
export CCACHE_DIR=/root/.ccache
export CCACHE_SLOPPINESS="file_macro,time_macros,include_file_mtime,include_file_ctime"
export KBUILD_BUILD_TIMESTAMP="Thu Jan 1 00:00:00 UTC 2026"
export KBUILD_BUILD_USER="psyche"
export KBUILD_BUILD_HOST="hmos"
ccache -M 4G
mkdir -p out

make O=out LLVM=1 LLVM_IAS=0 CC=clang \
  CROSS_COMPILE=aarch64-linux-gnu- CROSS_COMPILE_ARM32=arm-linux-gnueabi- \
  vendor/kona-perf_defconfig vendor/xiaomi/sm8250-common.config vendor/xiaomi/psyche.config

./scripts/kconfig/merge_config.sh -m -O out out/.config "$REPO/kernel/configs/hmos_psyche.config"

make O=out LLVM=1 LLVM_IAS=0 CC=clang \
  CROSS_COMPILE=aarch64-linux-gnu- CROSS_COMPILE_ARM32=arm-linux-gnueabi- olddefconfig

make -j"$(nproc)" O=out LLVM=1 LLVM_IAS=0 \
  CC="ccache clang" LD=ld.lld AR=llvm-ar NM=llvm-nm \
  OBJCOPY=llvm-objcopy OBJDUMP=llvm-objdump STRIP=llvm-strip \
  CROSS_COMPILE=aarch64-linux-gnu- CROSS_COMPILE_ARM32=arm-linux-gnueabi- Image

echo "=== [5/5] Packing ARM64 BusyBox ramdisk & Header v3 boot.img ==="
WORK=/root/psyche-boot-work
rm -rf "$WORK"
mkdir -p "$WORK/ramdisk"/{bin,sbin,usr/bin,usr/sbin,proc,sys,dev,tmp,run,hmos}
if [ ! -f /root/busybox-arm64.deb ]; then
  curl -fSL "http://ports.ubuntu.com/ubuntu-ports/pool/main/b/busybox/busybox-static_1.30.1-7ubuntu3_arm64.deb" \
    -o /root/busybox-arm64.deb
fi
dpkg-deb -x /root/busybox-arm64.deb "$WORK/bb-deb"
cp "$WORK/bb-deb/bin/busybox" "$WORK/ramdisk/bin/busybox"
chmod +x "$WORK/ramdisk/bin/busybox"
ln -sf busybox "$WORK/ramdisk/bin/sh"
cp "$REPO/ramdisk/init" "$WORK/ramdisk/init"
sed -i 's/\r$//' "$WORK/ramdisk/init"
chmod +x "$WORK/ramdisk/init"
(cd "$WORK/ramdisk" && find . | cpio -H newc -o --quiet | gzip -9 > "$WORK/ramdisk.cpio.gz")

mkdir -p "$OUT"
python3 "$REPO/tools/mkbootimg_v3.py" \
  --os_version 14.0.0 \
  --os_patch_level 2026-01 \
  --kernel "$KSRC/out/arch/arm64/boot/Image" \
  --ramdisk "$WORK/ramdisk.cpio.gz" \
  --cmdline "console=ttyMSM0,115200n8 androidboot.hardware=qcom androidboot.usbcontroller=a600000.dwc3 loop.max_part=7 printk.always_kmsg_dump=1" \
  -o "$OUT/hmos-stage3-boot.img"

ls -lh "$OUT/hmos-stage3-boot.img"
echo "WSL2_KERNEL_BUILD_SUCCESS"
