#!/bin/busybox sh
# Xiaomi 12X (psyche) HarmonyOS NEXT pre-init compat setup
# Executed by ramdisk/init right before switch_root -> /system/bin/init --second-stage

LOG=/hmos-store/logs/hmos-boot.log
ROOT=/hmos-root
COMPAT=/hmos-store/compat

log() {
  echo "[psyche-compat] $*" >> "$LOG"
  echo "[psyche-compat] $*" > /dev/kmsg 2>/dev/null || true
}

mknod_from_sys() {
  sys_dev="$1"
  dst="$2"
  mode="$3"
  if [ -r "$sys_dev/dev" ]; then
    mm="$(/bin/busybox cat "$sys_dev/dev")"
    maj="${mm%%:*}"
    min="${mm##*:}"
    /bin/busybox mkdir -p "$(/bin/busybox dirname "$dst")"
    /bin/busybox rm -f "$dst"
    /bin/busybox mknod "$dst" c "$maj" "$min" 2>>"$LOG"
    /bin/busybox chmod "$mode" "$dst" 2>/dev/null || true
  fi
}

log "=== Applying Xiaomi 12X (psyche) Stage 2 graphics & PID1 init overlays ==="

# 0. Copy busybox into /compat/bin so it survives switch_root, and expose persistent logs
/bin/busybox mkdir -p "$COMPAT/bin" "$COMPAT/etc" "$COMPAT/logs"
/bin/busybox cp -f /bin/busybox "$COMPAT/bin/busybox"
/bin/busybox chmod 0755 "$COMPAT/bin/busybox" "$COMPAT/bin/psyche-console.sh" 2>/dev/null || true
/bin/busybox mount --bind /hmos-store/logs "$ROOT/compat/logs" 2>>"$LOG" || true

# 1. CRITICAL: Mount a real tmpfs on $ROOT/dev so switch_root does NOT wipe /dev!
# (LineageOS 4.19 kernel has no devtmpfs, so ramdisk /dev was on rootfs and got wiped on switch_root)
/bin/busybox umount -l "$ROOT/dev" 2>/dev/null || true
/bin/busybox mount -t tmpfs -o mode=0755,size=32m tmpfs "$ROOT/dev" 2>>"$LOG" \
  && log "Mounted real tmpfs on /hmos-root/dev OK" || log "FAILED tmpfs /hmos-root/dev"

/bin/busybox mknod "$ROOT/dev/null" c 1 3; /bin/busybox chmod 0666 "$ROOT/dev/null"
/bin/busybox mknod "$ROOT/dev/zero" c 1 5; /bin/busybox chmod 0666 "$ROOT/dev/zero"
/bin/busybox mknod "$ROOT/dev/random" c 1 8; /bin/busybox chmod 0666 "$ROOT/dev/random"
/bin/busybox mknod "$ROOT/dev/urandom" c 1 9; /bin/busybox chmod 0666 "$ROOT/dev/urandom"
/bin/busybox mknod "$ROOT/dev/kmsg" c 1 11; /bin/busybox chmod 0660 "$ROOT/dev/kmsg"
/bin/busybox mknod "$ROOT/dev/tty" c 5 0; /bin/busybox chmod 0666 "$ROOT/dev/tty"
/bin/busybox mknod "$ROOT/dev/console" c 5 1; /bin/busybox chmod 0600 "$ROOT/dev/console"

/bin/busybox mkdir -p \
  "$ROOT/dev/pts" "$ROOT/dev/shm" "$ROOT/dev/dri" "$ROOT/dev/input" \
  "$ROOT/dev/binderfs" "$ROOT/dev/__parameters__" \
  "$ROOT/dev/socket" "$ROOT/dev/unix/socket" \
  "$ROOT/dev/block/by-name" "$ROOT/dev/block/mapper"
/bin/busybox mount -t devpts -o mode=0620,ptmxmode=0666 devpts "$ROOT/dev/pts" 2>>"$LOG" || true
/bin/busybox ln -sf pts/ptmx "$ROOT/dev/ptmx"

# Populate real hardware & IPC char nodes from /sys/class
mknod_from_sys /sys/class/misc/access_token_id "$ROOT/dev/access_token_id" 0666
mknod_from_sys /sys/class/misc/ashmem "$ROOT/dev/ashmem" 0666
mknod_from_sys /sys/class/misc/ion "$ROOT/dev/ion" 0666
mknod_from_sys /sys/class/kgsl/kgsl-3d0 "$ROOT/dev/kgsl-3d0" 0666
mknod_from_sys /sys/class/drm/card0 "$ROOT/dev/dri/card0" 0666
mknod_from_sys /sys/class/drm/renderD128 "$ROOT/dev/dri/renderD128" 0666
mknod_from_sys /sys/class/tty/ttyGS0 "$ROOT/dev/ttyGS0" 0666
for ev in /sys/class/input/event*; do
  [ -d "$ev" ] || continue
  evname="${ev##*/}"
  mknod_from_sys "$ev" "$ROOT/dev/input/$evname" 0666
done

# Mount binderfs inside $ROOT/dev/binderfs and expose /dev/binder, hwbinder, vndbinder
if /bin/busybox mount -t binder binder "$ROOT/dev/binderfs" 2>>"$LOG"; then
  /bin/busybox chmod 0666 "$ROOT/dev/binderfs"/* 2>/dev/null || true
  /bin/busybox ln -sf /dev/binderfs/binder "$ROOT/dev/binder"
  /bin/busybox ln -sf /dev/binderfs/hwbinder "$ROOT/dev/hwbinder"
  /bin/busybox ln -sf /dev/binderfs/vndbinder "$ROOT/dev/vndbinder"
  log "Mounted binderfs inside /hmos-root/dev/binderfs OK"
else
  log "FAILED binderfs in /hmos-root/dev/binderfs"
fi

# 2. Kill the initramfs background ttyGS0 shell loop and spawn a switch_root-proof console daemon
for pid in $(/bin/busybox ps -o pid,ppid,comm | /bin/busybox awk '$2==1 && $1!=1 && $1!='$$' {print $1}'); do
  /bin/busybox kill -9 "$pid" 2>/dev/null || true
done
(
  cd "$ROOT"
  exec /bin/busybox setsid /bin/busybox chroot "$ROOT" /compat/bin/busybox sh /compat/bin/psyche-console.sh </dev/null >/dev/null 2>&1
) &
log "Spawned chrooted COM6 console daemon pid=$!"

# 3. Ensure /compat/lib and /compat/lib64 are in ld-musl search path (OverlayFS upperdir)
LD_PATH="$ROOT/system/etc/ld-musl-aarch64.path"
if [ -f "$LD_PATH" ]; then
  if ! /bin/busybox grep -q "/compat/lib" "$LD_PATH"; then
    CUR="$(/bin/busybox cat "$LD_PATH")"
    echo "/compat/lib:/compat/lib64:${CUR}" > "$LD_PATH"
    log "Updated ld-musl-aarch64.path"
  fi
fi

# 4. Ensure libz.so / libnative_window.so / libEGL_impl.so / libGLESv2_impl.so symlinks in /compat/lib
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

# Expose Mesa EGL/GLESv2 cleanly via /compat/lib (avoid stacking bind mounts onto libmaleoon_v500.so symlink)
[ -f "$COMPAT/lib/libEGL.so" ] && /bin/busybox ln -sf libEGL.so "$COMPAT/lib/libEGL_impl.so"
[ -f "$COMPAT/lib/libGLESv2.so" ] && /bin/busybox ln -sf libGLESv2.so "$COMPAT/lib/libGLESv2_impl.so"
[ -f "$COMPAT/lib/libGLESv2.so" ] && /bin/busybox ln -sf libGLESv2.so "$COMPAT/lib/libGLESv3_impl.so"

# 5. Hide donor Kirin hardware autostart .cfg directories (AnyHarmonyOSNext pattern)
for hide_dir in \
  "$ROOT/system/etc/init" \
  "$ROOT/sys_prod/etc/init" \
  "$ROOT/preload/etc/init" \
  "$ROOT/vendor/etc/init" \
  "$ROOT/cust/etc/init"; do
  if [ -d "$hide_dir" ]; then
    /bin/busybox mount -t tmpfs -o mode=0755,size=1m tmpfs "$hide_dir" 2>>"$LOG" \
      && log "Hid donor init dir: ${hide_dir#$ROOT}" \
      || log "WARN hide failed: ${hide_dir#$ROOT}"
  fi
done

# 6. Replace /system/etc/init.cfg, fstab.required, and install hdf_default.hcb
if [ -f "$COMPAT/etc/psyche-init.cfg" ]; then
  /bin/busybox cp -f "$COMPAT/etc/psyche-init.cfg" "$ROOT/system/etc/init.cfg"
  /bin/busybox chmod 0644 "$ROOT/system/etc/init.cfg"
  log "Installed psyche-init.cfg -> /system/etc/init.cfg"
fi

if [ -f "$COMPAT/etc/hdf_default.hcb" ]; then
  /bin/busybox mkdir -p "$ROOT/system/etc/hdfconfig" "$ROOT/chip_prod/etc/hdfconfig"
  for hdst in \
    "$ROOT/system/etc/hdfconfig/hdf_default.hcb" \
    "$ROOT/system/etc/hdfconfig/hdf_psyche.hcb" \
    "$ROOT/system/etc/hdfconfig/hdf_qcom.hcb" \
    "$ROOT/chip_prod/etc/hdfconfig/hdf_default.hcb"; do
    /bin/busybox cp -f "$COMPAT/etc/hdf_default.hcb" "$hdst"
    /bin/busybox chmod 0644 "$hdst"
  done
  log "Installed hdf_default.hcb -> /system & /chip_prod"
fi

# 6b. Install psyche desktop SA profiles (eager installs SA:511, clean foundation-app-core, device_manager SA:4802)
for prof in installs.json foundation.json device_manager.json; do
  if [ -f "$COMPAT/etc/$prof" ]; then
    /bin/busybox cp -f "$COMPAT/etc/$prof" "$ROOT/system/profile/$prof"
    /bin/busybox chmod 0644 "$ROOT/system/profile/$prof"
    log "Installed /system/profile/$prof"
  fi
done

# Turn OLED panel backlight up to visible level (2048 / 4095)
echo 2048 > /sys/class/backlight/panel0-backlight/brightness 2>/dev/null || true

echo "# Physical userdata already mounted by psyche bootstrap; never format here." > "$ROOT/system/etc/fstab.required"
/bin/busybox chmod 0644 "$ROOT/system/etc/fstab.required"
/bin/busybox mkdir -p "$ROOT/system/etc/param"
echo "persist.init.debug.loglevel=0" > "$ROOT/system/etc/param/psyche_debug.para"
/bin/busybox chmod 0644 "$ROOT/system/etc/param/psyche_debug.para"
log "Installed fstab.required stub + psyche_debug.para"

# 7. Mount selinuxfs & force SELINUX=permissive so /system/bin/init loads HarmonyOS SELinux policy in permissive mode
/bin/busybox mkdir -p /sys/fs/selinux "$ROOT/sys/fs/selinux"
if /bin/busybox mount -t selinuxfs selinuxfs /sys/fs/selinux 2>>"$LOG"; then
  /bin/busybox mount --bind /sys/fs/selinux "$ROOT/sys/fs/selinux" 2>>"$LOG" || true
  echo 0 > /sys/fs/selinux/enforce 2>/dev/null || true
  log "Mounted selinuxfs (permissive) OK"
else
  log "WARN mount selinuxfs failed"
fi
if [ -f "$ROOT/system/etc/selinux/config" ]; then
  echo "SELINUX=permissive" > "$ROOT/system/etc/selinux/config"
  /bin/busybox chmod 0644 "$ROOT/system/etc/selinux/config"
  log "Set /system/etc/selinux/config -> SELINUX=permissive"
fi

# 7b. Patch /proc/cmdline inside /hmos-root with ohos.boot.hardware & permissive selinux
if [ -r /proc/cmdline ]; then
  CMDLINE="$(/bin/busybox cat /proc/cmdline)"
  echo "${CMDLINE} ohos.boot.hardware=psyche ohos.boot.selinux=permissive androidboot.selinux=permissive" > /hmos-ram/cmdline
  /bin/busybox chmod 0444 /hmos-ram/cmdline
  /bin/busybox mount --bind /hmos-ram/cmdline "$ROOT/proc/cmdline" 2>>"$LOG" \
    && log "Bound patched /proc/cmdline OK" || log "WARN bind /proc/cmdline failed"
fi

# 8. Prepare /mnt/data (MS_SHARED) and /mnt/sandbox
/bin/busybox mkdir -p "$ROOT/mnt/data" "$ROOT/mnt/sandbox"
/bin/busybox mount -t tmpfs -o mode=0755,size=32m tmpfs "$ROOT/mnt/data" 2>>"$LOG" || true
/bin/busybox mount --make-shared "$ROOT/mnt/data" 2>/dev/null || true

# 9. Bind-mount Xiaomi 12X Display Composer VDI & Buffer Allocator VDI over Kirin vendor blobs
if [ -f "$COMPAT/lib64/libdisplay_composer_vdi_impl.z.so" ] && [ -f "$ROOT/vendor/lib64/libdisplay_composer_vdi_impl.z.so" ]; then
  /bin/busybox mount --bind "$COMPAT/lib64/libdisplay_composer_vdi_impl.z.so" "$ROOT/vendor/lib64/libdisplay_composer_vdi_impl.z.so" 2>>"$LOG" \
    && log "Bound libdisplay_composer_vdi_impl.z.so OK" || log "FAILED bind composer VDI"
fi

if [ -f "$COMPAT/lib64/libdisplay_buffer_vdi_impl.z.so" ] && [ -f "$ROOT/vendor/lib64/passthrough/indirect/libdisplay_buffer_vdi_impl.z.so" ]; then
  /bin/busybox mount --bind "$COMPAT/lib64/libdisplay_buffer_vdi_impl.z.so" "$ROOT/vendor/lib64/passthrough/indirect/libdisplay_buffer_vdi_impl.z.so" 2>>"$LOG" \
    && log "Bound libdisplay_buffer_vdi_impl.z.so OK" || log "FAILED bind buffer VDI"
fi

# 10. Bind-mount Mesa Turnip Adreno 650 KGSL Vulkan ICD over Kirin v500 ICD
if [ -f "$COMPAT/share/vulkan/icd.d/freedreno_icd.aarch64.json" ] && [ -f "$ROOT/vendor/etc/vulkan/icd.d/vulkan_driver_v500.json" ]; then
  /bin/busybox mount --bind "$COMPAT/share/vulkan/icd.d/freedreno_icd.aarch64.json" "$ROOT/vendor/etc/vulkan/icd.d/vulkan_driver_v500.json" 2>>"$LOG" \
    && log "Bound freedreno_icd.aarch64.json -> vulkan_driver_v500.json OK" || log "FAILED bind Vulkan ICD"
fi

# 11. Prepare persistent HarmonyOS /data directory skeleton
for d in \
  service/el0/access_token service/el0/render_service service/el0/startup/init \
  service/el1/public service/el1/startup/parameters service/el2 \
  chipset/el1 chipset/el2 app/el1 app/el2 misc/el1 misc/el2 \
  log/hilog log/dict local/tmp samgr system/RTShaderCache storage/el1/bundle storage/el2/base; do
  /bin/busybox mkdir -p "$ROOT/data/$d"
done

log "=== psyche-compat overlay setup finished ==="
/bin/busybox sync
