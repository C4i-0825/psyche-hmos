#!/usr/bin/env bash
# One-shot WSL2 Ubuntu 22.04 environment setup for Xiaomi 12X (psyche) HarmonyOS NEXT
set -euo pipefail

echo "=== 1/4 Installing Linux 4.19 kernel + Mesa 3D + cross-compile dependencies ==="
sudo apt-get update
sudo apt-get install -y --no-install-recommends \
  bc bison build-essential byacc ccache cpio curl device-tree-compiler flex git kmod \
  libelf-dev libncurses-dev libssl-dev lz4 ninja-build pkg-config python3 python3-mako \
  python3-pip unzip u-boot-tools xz-utils zip zlib1g-dev zstd \
  clang-14 lld-14 llvm-14 \
  gcc-aarch64-linux-gnu binutils-aarch64-linux-gnu \
  gcc-arm-linux-gnueabi binutils-arm-linux-gnueabi \
  glslang-tools spirv-tools busybox-static erofs-utils

sudo pip3 install --no-cache-dir --upgrade meson ninja mako

echo "=== 2/4 Linking Clang 14 toolchain into ~/clang/bin ==="
mkdir -p "$HOME/clang/bin"
for t in clang clang++ ld.lld llvm-ar llvm-nm llvm-objcopy llvm-objdump llvm-strip llvm-readelf; do
  ln -sf "/usr/bin/${t}-14" "$HOME/clang/bin/${t}"
done
"$HOME/clang/bin/clang" --version

echo "=== 3/4 Downloading OpenHarmony 5.1.0 Public Native SDK ==="
if [ ! -d "$HOME/ohos-sdk/linux/native" ]; then
  mkdir -p "$HOME/ohos-sdk/linux"
  curl -fSL "https://repo.huaweicloud.com/openharmony/os/5.1.0-Release/ohos-sdk-windows_linux-public.tar.gz" \
    -o "$HOME/ohos-sdk.tar.gz"
  tar -xzf "$HOME/ohos-sdk.tar.gz" -C "$HOME/ohos-sdk" --wildcards '*native-linux-*.zip'
  rm -f "$HOME/ohos-sdk.tar.gz"
  NATIVE_ZIP="$(find "$HOME/ohos-sdk" -name 'native-linux-*.zip' | head -n 1)"
  unzip -q "$NATIVE_ZIP" -d "$HOME/ohos-sdk/linux"
  rm -f "$NATIVE_ZIP"
fi
"$HOME/ohos-sdk/linux/native/llvm/bin/clang" --version

echo "=== 4/4 Configuring ccache (4 GiB) & workspace symlink ==="
ccache -M 4G
ln -sfn /mnt/c/Users/heqin/Desktop/12xios/psyche-hmos "$HOME/psyche-hmos"
echo "WSL2 build environment is 100% READY!"
