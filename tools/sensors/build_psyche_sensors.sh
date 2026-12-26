#!/usr/bin/env bash
set -euo pipefail

SDK=/root/ohos-sdk/linux/native
SYSROOT=$SDK/sysroot
CC=$SDK/llvm/bin/clang
CXX=$SDK/llvm/bin/clang++
AR=$SDK/llvm/bin/llvm-ar
STRIP=$SDK/llvm/bin/llvm-strip

REPO=/mnt/c/Users/heqin/Desktop/12xios/psyche-hmos
SRC=$REPO/tools/sensors
QRTR=$REPO/vendor-ref/anyhmos_xiaomi_sheng/compat/audio/pd-mapper
GEN=/root/sensor-gen
DEPS=/root/hmos-deps/source
LINK=/root/vib-link
ULINK=/root/useriam-link
OUT=/root/sensor-build
mkdir -p "$OUT"

COMMON=(--target=aarch64-linux-ohos --sysroot="$SYSROOT" -O2 -Wall -Wextra)
CFLAGS=("${COMMON[@]}" -std=c11 -D_GNU_SOURCE -fPIC -pthread -I"$SRC" -I"$QRTR")

echo "[1/3] Compiling SSC backend + QRTR + time..."
$CC "${CFLAGS[@]}" -c "$SRC/ssc_backend.c" -o "$OUT/ssc_backend.o"
$CC "${CFLAGS[@]}" -c "$QRTR/qrtr.c" -o "$OUT/qrtr.o"
$CC "${CFLAGS[@]}" -c "$QRTR/logging.c" -o "$OUT/logging.o"
$CC "${CFLAGS[@]}" -c "$SRC/ssc_time.c" -o "$OUT/ssc_time.o"
$AR rcs "$OUT/libssc_backend.a" "$OUT/ssc_backend.o" "$OUT/qrtr.o" "$OUT/logging.o"

INCLUDES=(
  -I"$SRC"
  -I"$GEN"
  -I"$GEN/sensor"
  -I"$DEPS/commonlibrary_c_utils/base/include"
  -I"$DEPS/communication_ipc/interfaces/innerkits/ipc_core/include"
  -I"$DEPS/drivers_hdf_core/interfaces/inner_api/hdi"
  -I"$DEPS/drivers_hdf_core/interfaces/inner_api/utils"
  -I"$DEPS/drivers_hdf_core/interfaces/inner_api/osal/uhdf"
  -I"$DEPS/drivers_hdf_core/interfaces/inner_api/ipc"
  -I"$DEPS/drivers_hdf_core/interfaces/inner_api/core"
  -I"$DEPS/hiviewdfx_hilog/interfaces/native/innerkits/include"
)

CPPFLAGS=("${COMMON[@]}" -std=c++17 -fPIC -fvisibility=hidden -fno-rtti
          -include "$REPO/vendor-ref/anyhmos_xiaomi_sheng/compat/platform/platform_cpp_config.h"
          -mbranch-protection=pac-ret -fstack-protector-strong "${INCLUDES[@]}")

BASE_LIBS=("$LINK/libutils.z.so" "$LINK/libc++.so" "$LINK/libipc_single.z.so" "$LINK/libipc_common.z.so")
SYS_LIBS=("$SYSROOT/usr/lib/aarch64-linux-ohos/libc.so" "$LINK/libhilog.so")

echo "[2/3] Compiling libsensor_interface_service_3.1.z.so..."
$CXX "${CPPFLAGS[@]}" -shared -Wl,--no-undefined -Wl,-z,relro,-z,now \
  -Wl,-soname,libsensor_interface_service_3.1.z.so \
  "$SRC/sensor_interface_service.cpp" "$OUT/libssc_backend.a" "$OUT/ssc_time.o" \
  "${BASE_LIBS[@]}" "${SYS_LIBS[@]}" \
  -o "$OUT/libsensor_interface_service_3.1.z.so"

echo "[3/3] Compiling psyche_sensor_hdi_publisher..."
PUB_INCLUDES=(
  -I"$DEPS/drivers_hdf_core/interfaces/inner_api/hdi/base"
  -I"$DEPS/drivers_hdf_core/interfaces/inner_api/hdi"
  -I"$DEPS/drivers_hdf_core/interfaces/inner_api/ipc"
  -I"$DEPS/drivers_hdf_core/interfaces/inner_api/core"
)
HDI_LIBS=("$LINK/libhdi.z.so")
[ -f "$LINK/libhdi_base.z.so" ] && HDI_LIBS+=("$LINK/libhdi_base.z.so")
[ -f "$ULINK/libhdi_base.z.so" ] && HDI_LIBS+=("$ULINK/libhdi_base.z.so")

$CXX "${PUB_INCLUDES[@]}" "${CPPFLAGS[@]}" \
  -fno-exceptions -nostdlib++ -Wl,--no-undefined \
  -Wl,--dynamic-linker=/system/lib/ld-musl-aarch64.so.1 \
  -Wl,-rpath,/system/lib64:/system/lib64/chipset-sdk:/system/lib64/chipset-sdk-sp:/system/lib64/platformsdk \
  "$SRC/sensor_hdi_publisher.cpp" \
  "${HDI_LIBS[@]}" "${BASE_LIBS[@]}" "${SYS_LIBS[@]}" "$ULINK/libbegetutil.z.so" \
  -o "$OUT/psyche_sensor_hdi_publisher"

$STRIP "$OUT/libsensor_interface_service_3.1.z.so" "$OUT/psyche_sensor_hdi_publisher"
cp -f "$OUT/libsensor_interface_service_3.1.z.so" "$SRC/libsensor_interface_service_3.1.z.so"
cp -f "$OUT/psyche_sensor_hdi_publisher" "$SRC/psyche_sensor_hdi_publisher"
ls -lh "$SRC/libsensor_interface_service_3.1.z.so" "$SRC/psyche_sensor_hdi_publisher"
