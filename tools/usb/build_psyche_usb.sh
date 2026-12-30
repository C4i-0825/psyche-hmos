#!/usr/bin/env bash
set -euo pipefail

SDK=/root/ohos-sdk/linux/native
SYSROOT=$SDK/sysroot
CXX=$SDK/llvm/bin/clang++
STRIP=$SDK/llvm/bin/llvm-strip

REPO=/mnt/c/Users/heqin/Desktop/12xios/psyche-hmos
SRC=$REPO/tools/usb
DEPS=/root/hmos-deps/source
LINK=/root/vib-link
ULINK=/root/useriam-link
OUT=/root/usb-build
mkdir -p "$OUT"

INCLUDES=(
  -I"$DEPS/commonlibrary_c_utils/base/include"
  -I"$DEPS/communication_ipc/interfaces/innerkits/ipc_core/include"
  -I"$DEPS/drivers_hdf_core/interfaces/inner_api/hdi/base"
  -I"$DEPS/drivers_hdf_core/interfaces/inner_api/hdi"
  -I"$DEPS/drivers_hdf_core/interfaces/inner_api/utils"
  -I"$DEPS/drivers_hdf_core/interfaces/inner_api/osal/uhdf"
  -I"$DEPS/drivers_hdf_core/interfaces/inner_api/ipc"
  -I"$DEPS/drivers_hdf_core/interfaces/inner_api/core"
  -I"$DEPS/hiviewdfx_hilog/interfaces/native/innerkits/include"
)

CPPFLAGS=(
  --target=aarch64-linux-ohos --sysroot="$SYSROOT" -O2 -std=c++17
  -fPIC -fno-rtti -fno-exceptions
  -include "$REPO/vendor-ref/anyhmos_xiaomi_sheng/compat/platform/platform_cpp_config.h"
  -mbranch-protection=pac-ret -fstack-protector-strong
  "${INCLUDES[@]}"
)

BASE_LIBS=("$LINK/libutils.z.so" "$LINK/libc++.so" "$LINK/libipc_single.z.so" "$LINK/libipc_common.z.so")
SYS_LIBS=("$SYSROOT/usr/lib/aarch64-linux-ohos/libc.so" "$LINK/libhilog.so")
HDI_LIBS=("$LINK/libhdi.z.so")

$CXX "${CPPFLAGS[@]}" \
  -nostdlib++ -Wl,--no-undefined -Wl,--allow-shlib-undefined \
  -Wl,--dynamic-linker=/system/lib/ld-musl-aarch64.so.1 \
  -Wl,-rpath,/vendor/lib64:/system/lib64:/system/lib64/chipset-sdk:/system/lib64/chipset-sdk-sp:/system/lib64/chipset-pub-sdk:/system/lib64/platformsdk \
  "$SRC/psyche_usb_hdi_publisher.cpp" \
  "${HDI_LIBS[@]}" "${BASE_LIBS[@]}" "${SYS_LIBS[@]}" "$ULINK/libbegetutil.z.so" \
  -o "$OUT/psyche_usb_hdi_publisher"

$STRIP "$OUT/psyche_usb_hdi_publisher"
cp -f "$OUT/psyche_usb_hdi_publisher" "$SRC/psyche_usb_hdi_publisher"
base64 -w 76 "$SRC/psyche_usb_hdi_publisher" > "$SRC/psyche_usb_hdi_publisher.b64"
ls -lh "$SRC/psyche_usb_hdi_publisher"
