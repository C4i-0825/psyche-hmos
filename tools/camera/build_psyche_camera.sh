#!/usr/bin/env bash
set -euo pipefail

SDK=/root/ohos-sdk/linux/native
SYSROOT=$SDK/sysroot
CC=$SDK/llvm/bin/clang
CXX=$SDK/llvm/bin/clang++
STRIP=$SDK/llvm/bin/llvm-strip

REPO=/mnt/c/Users/heqin/Desktop/12xios/psyche-hmos
SRC=$REPO/tools/camera
GEN=/root/camera-gen
DEPS=/root/hmos-deps/source
LINK=/root/vib-link
ULINK=/root/useriam-link
OUT=/root/camera-build
mkdir -p "$OUT"

echo "[1/3] Compiling bionic psyche_camx_daemon + libcamx_prop_shim.so..."
bash "$SRC/build_camx.sh"
$CC --target=aarch64-linux-android29 -fuse-ld=lld -nostdlib -fPIE -pie \
  --sysroot="$SYSROOT" \
  -isystem "$SYSROOT/usr/include/aarch64-linux-ohos" \
  -Wl,--dynamic-linker=/system/bin/linker64 \
  /root/bionic-stubs/crt.S "$SRC/psyche_camx_daemon.c" \
  /root/bionic-stubs/libc.so /root/bionic-stubs/libdl.so \
  -o "$SRC/psyche_camx_daemon"
base64 -w 76 "$SRC/psyche_camx_daemon" > "$SRC/psyche_camx_daemon.b64"

echo "[2/3] Creating libsurface.z.so link stub..."
cat > "$OUT/surface_stub.cpp" << 'EOF'
#include "surface_shim.h"
namespace OHOS {
sptr<Surface> Surface::CreateSurfaceAsProducer(sptr<IBufferProducer> &producer) {
    (void)producer;
    return nullptr;
}
}
EOF

INCLUDES=(
  -I"$SRC"
  -I"$GEN"
  -I"$GEN/camera"
  -I"$GEN/camera/metadata"
  -I"$DEPS/drivers_interface/camera/sequenceable/buffer_producer"
  -I"$DEPS/drivers_interface/camera/metadata/include"
  -I"$DEPS/commonlibrary_c_utils/base/include"
  -I"$DEPS/communication_ipc/interfaces/innerkits/ipc_core/include"
  -I"$DEPS/drivers_hdf_core/interfaces/inner_api/hdi/base"
  -I"$DEPS/drivers_hdf_core/interfaces/inner_api/hdi"
  -I"$DEPS/drivers_hdf_core/interfaces/inner_api/utils"
  -I"$DEPS/drivers_hdf_core/interfaces/inner_api/osal/uhdf"
  -I"$DEPS/drivers_hdf_core/interfaces/inner_api/ipc"
  -I"$DEPS/drivers_hdf_core/interfaces/inner_api/core"
  -I/root/useriam-inc
  -I"$DEPS/hiviewdfx_hilog/interfaces/native/innerkits/include"
)

CPPFLAGS=(
  --target=aarch64-linux-ohos --sysroot="$SYSROOT" -O2 -std=c++17 -Wno-c99-designator
  -fPIC -fno-rtti -fno-exceptions
  -include "$REPO/vendor-ref/anyhmos_xiaomi_sheng/compat/platform/platform_cpp_config.h"
  -mbranch-protection=pac-ret -fstack-protector-strong
  -Dsurface_h_shim
  "${INCLUDES[@]}"
)

# Provide surface.h redirect to surface_shim.h and hdi_log.h
ln -sf "$SRC/surface_shim.h" "$OUT/surface.h"
cat > "$OUT/hdi_log.h" << 'EOF'
#pragma once
#define HDI_CAMERA_LOGE(fmt, ...) ((void)0)
#define HDI_CAMERA_LOGI(fmt, ...) ((void)0)
#define HDI_CAMERA_LOGW(fmt, ...) ((void)0)
#define HDI_CAMERA_LOGD(fmt, ...) ((void)0)
EOF
CPPFLAGS+=(-I"$OUT")

$CXX "${CPPFLAGS[@]}" -shared -Wl,-soname,libsurface.z.so \
  "$OUT/surface_stub.cpp" "$LINK/libc++.so" "$LINK/libutils.z.so" "$LINK/libipc_single.z.so" \
  "$SYSROOT/usr/lib/aarch64-linux-ohos/libc.so" \
  -o "$OUT/libsurface.z.so"

echo "[3/3] Compiling psyche_camera_hdi_publisher..."
SRCS=(
  "$SRC/psyche_camera_hdi_publisher.cpp"
  "$GEN/camera/v1_0/types.cpp"
  "$GEN/camera/v1_0/camera_host_stub.cpp"
  "$GEN/camera/v1_0/camera_device_stub.cpp"
  "$GEN/camera/v1_0/stream_operator_stub.cpp"
  "$GEN/camera/v1_0/offline_stream_operator_stub.cpp"
  "$GEN/camera/v1_0/camera_host_callback_proxy.cpp"
  "$GEN/camera/v1_0/camera_device_callback_proxy.cpp"
  "$GEN/camera/v1_0/stream_operator_callback_proxy.cpp"
  "$DEPS/drivers_interface/camera/sequenceable/buffer_producer/buffer_producer_sequenceable.cpp"
  "$DEPS/drivers_interface/camera/metadata/src/camera_metadata_info.cpp"
  "$DEPS/drivers_interface/camera/metadata/src/camera_metadata_operator.cpp"
  "$DEPS/drivers_interface/camera/metadata/src/metadata_utils.cpp"
)

OBJS=()
for f in "${SRCS[@]}"; do
  base=$(basename "$f" .cpp)
  $CXX "${CPPFLAGS[@]}" -c "$f" -o "$OUT/${base}.o"
  OBJS+=("$OUT/${base}.o")
done

BASE_LIBS=("$LINK/libutils.z.so" "$LINK/libc++.so" "$LINK/libipc_single.z.so" "$LINK/libipc_common.z.so")
SYS_LIBS=("$SYSROOT/usr/lib/aarch64-linux-ohos/libc.so" "$SYSROOT/usr/lib/aarch64-linux-ohos/libnative_window.so" "$LINK/libhilog.so")
HDI_LIBS=("$LINK/libhdi.z.so")

$CXX --target=aarch64-linux-ohos --sysroot="$SYSROOT" \
  -nostdlib++ -Wl,--no-undefined -Wl,--allow-shlib-undefined \
  -Wl,--dynamic-linker=/system/lib/ld-musl-aarch64.so.1 \
  -Wl,-rpath,/system/lib64:/system/lib64/chipset-sdk:/system/lib64/chipset-sdk-sp:/system/lib64/chipset-pub-sdk:/system/lib64/platformsdk \
  "${OBJS[@]}" \
  "$OUT/libsurface.z.so" \
  "${HDI_LIBS[@]}" "${BASE_LIBS[@]}" "${SYS_LIBS[@]}" "$ULINK/libbegetutil.z.so" "$ULINK/libsec_shared.z.so" \
  -o "$OUT/psyche_camera_hdi_publisher"

$STRIP "$OUT/psyche_camera_hdi_publisher"
cp -f "$OUT/psyche_camera_hdi_publisher" "$SRC/psyche_camera_hdi_publisher"
base64 -w 76 "$SRC/psyche_camera_hdi_publisher" > "$SRC/psyche_camera_hdi_publisher.b64"
ls -lh "$SRC/psyche_camx_daemon" "$SRC/libcamx_prop_shim.so" "$SRC/psyche_camera_hdi_publisher"
