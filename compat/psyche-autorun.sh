#!/bin/busybox sh
# Xiaomi 12X (psyche) HarmonyOS NEXT pre-init compat setup
# Executed by ramdisk/init right before switch_root -> /system/bin/init

LOG=/hmos-store/logs/hmos-boot.log
ROOT=/hmos-root
COMPAT=/hmos-store/compat

log() {
  echo "[psyche-compat] $*" >> "$LOG"
}

log "=== Applying Xiaomi 12X (psyche) Stage 2 graphics & compat overlays ==="

# 1. Ensure /compat/lib and /compat/lib64 are in ld-musl search path (OverlayFS upperdir)
LD_PATH="$ROOT/system/etc/ld-musl-aarch64.path"
if [ -f "$LD_PATH" ]; then
  if ! /bin/busybox grep -q "/compat/lib" "$LD_PATH"; then
    CUR="$(/bin/busybox cat "$LD_PATH")"
    echo "/compat/lib:/compat/lib64:${CUR}" > "$LD_PATH"
    log "Updated ld-musl-aarch64.path"
  fi
fi

# 2. Ensure libz.so / libnative_window.so symlinks exist in /compat/lib if donor uses .z.so
if [ ! -e "$ROOT/system/lib64/libz.so" ] && [ ! -e "$COMPAT/lib/libz.so" ]; then
  for cand in "$ROOT/system/lib64/libz.z.so" "$ROOT/system/lib64/chipset-pub-sdk/libz.z.so" "$ROOT/system/lib64/platformsdk/libz.z.so"; do
    if [ -f "$cand" ]; then
      /bin/busybox ln -sf "${cand#$ROOT}" "$COMPAT/lib/libz.so"
      log "Symlinked libz.so -> ${cand#$ROOT}"
      break
    fi
  done
fi

if [ ! -e "$ROOT/system/lib64/libnative_window.so" ] && [ ! -e "$COMPAT/lib/libnative_window.so" ]; then
  for cand in "$ROOT/system/lib64/platformsdk/libnative_window.so" "$ROOT/system/lib64/platformsdk/libnative_window.z.so" "$ROOT/system/lib64/libnative_window.z.so"; do
    if [ -f "$cand" ]; then
      /bin/busybox ln -sf "${cand#$ROOT}" "$COMPAT/lib/libnative_window.so"
      log "Symlinked libnative_window.so -> ${cand#$ROOT}"
      break
    fi
  done
fi

# 3. Bind-mount Xiaomi 12X Display Composer VDI & Buffer Allocator VDI over Kirin vendor blobs
if [ -f "$COMPAT/lib64/libdisplay_composer_vdi_impl.z.so" ] && [ -f "$ROOT/vendor/lib64/libdisplay_composer_vdi_impl.z.so" ]; then
  /bin/busybox mount --bind "$COMPAT/lib64/libdisplay_composer_vdi_impl.z.so" "$ROOT/vendor/lib64/libdisplay_composer_vdi_impl.z.so" 2>>"$LOG" \
    && log "Bound libdisplay_composer_vdi_impl.z.so OK" || log "FAILED bind composer VDI"
fi

if [ -f "$COMPAT/lib64/libdisplay_buffer_vdi_impl.z.so" ] && [ -f "$ROOT/vendor/lib64/passthrough/indirect/libdisplay_buffer_vdi_impl.z.so" ]; then
  /bin/busybox mount --bind "$COMPAT/lib64/libdisplay_buffer_vdi_impl.z.so" "$ROOT/vendor/lib64/passthrough/indirect/libdisplay_buffer_vdi_impl.z.so" 2>>"$LOG" \
    && log "Bound libdisplay_buffer_vdi_impl.z.so OK" || log "FAILED bind buffer VDI"
fi

# 4. Bind-mount Mesa Turnip Adreno 650 KGSL Vulkan ICD over Kirin v500 ICD
if [ -f "$COMPAT/share/vulkan/icd.d/freedreno_icd.aarch64.json" ] && [ -f "$ROOT/vendor/etc/vulkan/icd.d/vulkan_driver_v500.json" ]; then
  /bin/busybox mount --bind "$COMPAT/share/vulkan/icd.d/freedreno_icd.aarch64.json" "$ROOT/vendor/etc/vulkan/icd.d/vulkan_driver_v500.json" 2>>"$LOG" \
    && log "Bound freedreno_icd.aarch64.json -> vulkan_driver_v500.json OK" || log "FAILED bind Vulkan ICD"
fi

# 5. Bind-mount Mesa EGL / GLESv2 if vendor chipsetsdk provides Maleoon impls
for egl_tgt in "$ROOT/vendor/lib64/chipsetsdk/libEGL_impl.so" "$ROOT/vendor/lib64/libEGL_impl.so"; do
  if [ -f "$egl_tgt" ] && [ -f "$COMPAT/lib/libEGL.so" ]; then
    /bin/busybox mount --bind "$COMPAT/lib/libEGL.so" "$egl_tgt" 2>>"$LOG" && log "Bound libEGL.so -> $egl_tgt"
  fi
done
for gles_tgt in "$ROOT/vendor/lib64/chipsetsdk/libGLESv2_impl.so" "$ROOT/vendor/lib64/libGLESv2_impl.so" "$ROOT/vendor/lib64/chipsetsdk/libGLESv3_impl.so"; do
  if [ -f "$gles_tgt" ] && [ -f "$COMPAT/lib/libGLESv2.so" ]; then
    /bin/busybox mount --bind "$COMPAT/lib/libGLESv2.so" "$gles_tgt" 2>>"$LOG" && log "Bound libGLESv2.so -> $gles_tgt"
  fi
done

# 6. Prepare persistent HarmonyOS /data directory skeleton
for d in \
  service/el0/access_token service/el0/render_service service/el0/startup/init \
  service/el1/public service/el1/startup/parameters service/el2 \
  chipset/el1 chipset/el2 app/el1 app/el2 misc/el1 misc/el2 \
  log/hilog log/dict local/tmp samgr system/RTShaderCache storage/el1/bundle storage/el2/base; do
  /bin/busybox mkdir -p "$ROOT/data/$d"
done
/bin/busybox chmod 0777 "$ROOT/dev/kgsl-3d0" "$ROOT/dev/dri/card0" "$ROOT/dev/dri/renderD128" "$ROOT/dev/access_token_id" 2>/dev/null || true

log "=== psyche-compat overlay setup finished ==="
/bin/busybox sync
