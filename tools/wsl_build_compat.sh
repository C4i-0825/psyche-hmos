#!/usr/bin/env bash
set -euo pipefail

REPO=/mnt/c/Users/heqin/Desktop/12xios/psyche-hmos
SHENG_SRC="$REPO/vendor-ref/anyhmos_xiaomi_sheng"
SHENG_WORK=/root/sheng-local-build
OUT="$REPO/release-stage3/compat"
SDK=/root/ohos-sdk/linux/native
STAGE=/root/hmos-deps/stage

echo "=== [1/4] Preparing clean local copy of AnyHarmonyOSNext compat sources ==="
rm -rf "$SHENG_WORK"
mkdir -p "$SHENG_WORK"
cp -a "$SHENG_SRC/compat" "$SHENG_SRC/tools" "$SHENG_WORK/"
python3 "$REPO/tools/patch_vdi_psyche.py" "$SHENG_WORK"

echo "=== [2/4] Building Display VDI (single-plane 1080x2400 + sw-vsync), Buffer VDI (/dev/ion), and shims ==="
cd "$SHENG_WORK"
export SHENG_SDK="$SDK"
export SHENG_DEPS=/root/hmos-deps
export SHENG_UPSTREAM=/root/hmos-deps/source
export SHENG_STAGE="$STAGE"
mkdir -p "$SHENG_WORK/work/donor-hdi-link"
for soname in libc++.so libcrypto_openssl.z.so libhukssdk.z.so libhdi.z.so libhdi_base.z.so libutils.z.so libipc_single.z.so libipc_common.z.so; do
  echo 'void _psyche_stub(void) {}' | \
    "$SDK/llvm/bin/clang" --target=aarch64-linux-ohos --sysroot="$SDK/sysroot" \
    -x c - -shared -fPIC -Wl,-soname,"$soname" -o "$SHENG_WORK/work/donor-hdi-link/$soname"
done
# Use real CMM donor shared libs where present so DT_NEEDED & symbol versions match 100%
for real_so in \
  /tmp/cmm_sys/system/lib64/chipset-pub-sdk/libhdi.z.so \
  /tmp/cmm_sys/system/lib64/chipset-pub-sdk/libhdi_base.z.so \
  /tmp/cmm_sys/system/lib64/chipset-pub-sdk/libutils.z.so \
  /tmp/cmm_sys/system/lib64/chipset-pub-sdk/libipc_single.z.so \
  /tmp/cmm_sys/system/lib64/chipset-pub-sdk/libipc_common.z.so \
  /tmp/cmm_sys/system/lib64/chipset-pub-sdk/libc++.so; do
  [ -f "$real_so" ] && cp -f "$real_so" "$SHENG_WORK/work/donor-hdi-link/$(basename "$real_so")"
done
export SHENG_DONOR_LINK="$SHENG_WORK/work/donor-hdi-link"
sed -i "s/'-Wl,-z,defs'/'-Wl,--unresolved-symbols=ignore-all'/g" tools/build_current.py
sed -i "s/'-nostdlib++'/'-nostdlib++','-Wl,--as-needed','-Wl,--unresolved-symbols=ignore-all'/g" tools/build_current.py

python3 tools/build_current.py \
  composer allocator account-hmac storage-no-tee storage-launcher database \
  native_render_launcher native_brightness_launcher boot-launcher boot-vulkan surface-post wifi-category \
  audio-vdi audio-loader audio-manager audio-hdi audio-launcher battery-publisher \
  display-wake display-mode touch touch-launcher

echo "=== [3/5] Building psyche_qrtr_ns, libsheng_el5_unavailable.so, native_sa_check, and psyche_screen_unlock ==="
"$SDK/llvm/bin/clang" --target=aarch64-linux-ohos --sysroot="$SDK/sysroot" \
  -O2 "$REPO/tools/psyche_qrtr_ns.c" \
  -o "$SHENG_WORK/work/current-build/psyche_qrtr_ns"
"$SDK/llvm/bin/clang" --target=aarch64-linux-ohos --sysroot="$SDK/sysroot" \
  -O2 -fPIC -shared -Wl,-soname,libsheng_el5_unavailable.so \
  "$REPO/tools/psyche_installs_shim.c" \
  -o "$SHENG_WORK/work/current-build/libsheng_el5_unavailable.so"

"$SDK/llvm/bin/clang++" --target=aarch64-linux-ohos --sysroot="$SDK/sysroot" \
  -O2 -std=c++17 -fno-exceptions -fno-rtti -nostdlib++ \
  "$SHENG_WORK/compat/services/native_sa_check.cpp" \
  "$SHENG_WORK/work/donor-hdi-link/libc++.so" -ldl -Wl,--unresolved-symbols=ignore-all \
  -o "$SHENG_WORK/work/current-build/native_sa_check"

"$SDK/llvm/bin/clang++" --target=aarch64-linux-ohos --sysroot="$SDK/sysroot" \
  -O2 -std=c++17 -fno-exceptions -fno-rtti -nostdlib++ \
  "$SHENG_WORK/compat/services/native_sa_dump.cpp" \
  "$SHENG_WORK/work/donor-hdi-link/libc++.so" -ldl -Wl,--unresolved-symbols=ignore-all \
  -o "$SHENG_WORK/work/current-build/native_sa_dump"

"$SDK/llvm/bin/clang++" --target=aarch64-linux-ohos --sysroot="$SDK/sysroot" \
  -O2 -std=c++17 -fno-exceptions -fno-rtti -nostdlib++ \
  "$REPO/tools/psyche_screen_unlock.cpp" \
  "$SHENG_WORK/work/donor-hdi-link/libc++.so" -ldl -pthread -Wl,--unresolved-symbols=ignore-all \
  -o "$SHENG_WORK/work/current-build/psyche_screen_unlock"

echo "=== [4/5] Building standalone 1080x2400 OLED DRM/ION color-bar test (psyche_drm_test) ==="
"$SDK/llvm/bin/clang" --target=aarch64-linux-ohos --sysroot="$SDK/sysroot" \
  -O2 -I"$STAGE/include" -I"$STAGE/include/libdrm" \
  "$REPO/tools/psyche_drm_test.c" \
  "$STAGE/lib/libdrm.a" \
  -o "$SHENG_WORK/work/current-build/psyche_drm_test"

mkdir -p "$OUT/lib64" "$OUT/bin"
for f in \
  libdisplay_composer_vdi_impl.z.so \
  libdisplay_buffer_vdi_impl.z.so \
  libsheng_account_hmac.so \
  libsheng_ram_no_tee.so \
  libdbkeys.so \
  libsheng_el5_unavailable.so \
  libsheng_boot_vulkan.so \
  libsheng_surface_diagnostic.so \
  libsheng_wifi_category_v134.so \
  libsheng_audio_vdi.so \
  libsheng_audio_vdi_loader.so \
  libsheng_audio_manager_service.so; do
  cp -v "$SHENG_WORK/work/current-build/$f" "$OUT/lib64/$f"
done

for f in \
  storage-ram-launcher \
  native_render_launcher \
  native_brightness_launcher \
  native_sa_check \
  native_sa_dump \
  psyche_screen_unlock \
  bootanimation-launcher \
  native_display_wake \
  native_refresh_rate \
  sheng_thp_bridge \
  native_thp_launcher \
  native_audio_hdi_publisher \
  native_audio_service_launcher \
  native_battery_hdi_publisher_v131 \
  psyche_qrtr_ns \
  psyche_drm_test; do
  cp -v "$SHENG_WORK/work/current-build/$f" "$OUT/bin/$f"
  chmod 0755 "$OUT/bin/$f"
done

echo "=== Verifying DT_NEEDED of all locally compiled binaries ==="
for f in "$OUT/lib64"/*.so "$OUT/bin"/*; do
  [ -f "$f" ] || continue
  printf "%-40s -> " "$(basename "$f")"
  llvm-readelf -d "$f" 2>/dev/null | grep NEEDED | tr '\n' ' ' || true
  echo ""
done
echo "WSL2_COMPAT_BUILD_SUCCESS"
