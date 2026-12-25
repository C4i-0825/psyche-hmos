#!/bin/busybox sh
# Xiaomi 12X (psyche) HarmonyOS NEXT Stage 3 pre-init compat setup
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

log "=== Applying Xiaomi 12X (psyche) Stage 3 full 8-layer desktop overlays ==="

# 0. Copy busybox into /compat/bin so it survives switch_root, and expose persistent logs
/bin/busybox mkdir -p "$COMPAT/bin" "$COMPAT/etc" "$COMPAT/logs"
/bin/busybox cp -f /bin/busybox "$COMPAT/bin/busybox"
/bin/busybox chmod 0755 "$COMPAT/bin/busybox" "$COMPAT/bin/psyche-console.sh" "$COMPAT/bin/psyche-start-desktop.sh" 2>/dev/null || true
/bin/busybox mount --bind /hmos-store/logs "$ROOT/compat/logs" 2>>"$LOG" || true

# 1. CRITICAL: Mount a real tmpfs on $ROOT/dev so switch_root does NOT wipe /dev!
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
/bin/busybox ln -sf /proc/self/fd "$ROOT/dev/fd"
/bin/busybox ln -sf /proc/self/fd/0 "$ROOT/dev/stdin"
/bin/busybox ln -sf /proc/self/fd/1 "$ROOT/dev/stdout"
/bin/busybox ln -sf /proc/self/fd/2 "$ROOT/dev/stderr"

# Populate real hardware & IPC char nodes from /sys/class
mknod_from_sys /sys/class/misc/access_token_id "$ROOT/dev/access_token_id" 0666
# CRITICAL FIX (Layer 4): CMM-AL00 access_tokenid.c requires inode uid=3020 gid=3020 (access_token:access_token)!
/bin/busybox chown 3020:3020 "$ROOT/dev/access_token_id" 2>/dev/null || true
mknod_from_sys /sys/class/misc/ashmem "$ROOT/dev/ashmem" 0666
mknod_from_sys /sys/class/misc/ion "$ROOT/dev/ion" 0666
mknod_from_sys /sys/class/misc/uinput "$ROOT/dev/uinput" 0660
mknod_from_sys /sys/class/kgsl/kgsl-3d0 "$ROOT/dev/kgsl-3d0" 0666
mknod_from_sys /sys/class/drm/card0 "$ROOT/dev/dri/card0" 0666
mknod_from_sys /sys/class/drm/renderD128 "$ROOT/dev/dri/renderD128" 0666
mknod_from_sys /sys/class/tty/ttyGS0 "$ROOT/dev/ttyGS0" 0666
for ev in /sys/class/input/event*; do
  [ -d "$ev" ] || continue
  evname="${ev##*/}"
  mknod_from_sys "$ev" "$ROOT/dev/input/$evname" 0666
  /bin/busybox chown 6696:6696 "$ROOT/dev/input/$evname" 2>/dev/null || true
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

# Bring up loopback interface (127.0.0.1) for local HarmonyOS IPC/HTTP services
/bin/busybox ifconfig lo 127.0.0.1 up 2>/dev/null || true

# 2. Kill ALL initramfs sh/cttyhack processes (except PID 1 and this script) before spawning
# a single switch_root-proof console daemon so nothing competes for /dev/ttyGS0
for pid in $(/bin/busybox ps -o pid,comm | /bin/busybox awk -v me="$$" '$1!=1 && $1!=me && ($2=="sh" || $2=="busybox" || $2=="init") {print $1}'); do
  /bin/busybox kill -9 "$pid" 2>/dev/null || true
done
(
  cd "$ROOT"
  exec /bin/busybox setsid /bin/busybox chroot "$ROOT" /compat/bin/busybox sh /compat/bin/psyche-console.sh </dev/null >/dev/null 2>&1
) &
log "Spawned single chrooted COM6 console daemon pid=$!"

# 3. Install patched ld-musl-aarch64.path AND all 4 ld-musl-namespace-aarch64*.ini (Layer 7)
if [ -d "$COMPAT/etc/musl" ]; then
  for mf in "$COMPAT/etc/musl"/*; do
    [ -f "$mf" ] || continue
    bn="${mf##*/}"
    /bin/busybox cp -f "$mf" "$ROOT/system/etc/$bn"
    /bin/busybox chmod 0644 "$ROOT/system/etc/$bn"
  done
  log "Installed patched ld-musl path & 4 namespace .ini files OK"
else
  LD_PATH="$ROOT/system/etc/ld-musl-aarch64.path"
  if [ -f "$LD_PATH" ] && ! /bin/busybox grep -q "/compat/lib" "$LD_PATH"; then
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
# Never let Mesa libEGL.so / libGLESv2.so shadow OHOS /system/lib64/platformsdk/libEGL.so dispatcher!
if [ -f "$COMPAT/lib/libEGL.so" ] && [ ! -L "$COMPAT/lib/libEGL.so" ]; then
  /bin/busybox mv -f "$COMPAT/lib/libEGL.so" "$COMPAT/lib/libEGL_impl.so"
fi
if [ -f "$COMPAT/lib/libGLESv2.so.2.0.0" ]; then
  /bin/busybox mv -f "$COMPAT/lib/libGLESv2.so.2.0.0" "$COMPAT/lib/libGLESv2_impl.so"
fi
/bin/busybox rm -f "$COMPAT/lib/libEGL.so" "$COMPAT/lib/libGLESv2.so" "$COMPAT/lib/libGLESv2.so.2"
[ -f "$COMPAT/lib/libGLESv2_impl.so" ] && /bin/busybox ln -sf libGLESv2_impl.so "$COMPAT/lib/libGLESv1_impl.so"
[ -f "$COMPAT/lib/libGLESv2_impl.so" ] && /bin/busybox ln -sf libGLESv2_impl.so "$COMPAT/lib/libGLESv3_impl.so"

# 5. Hide donor Kirin hardware autostart .cfg directories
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

# 6. Replace /system/etc/init.cfg, fstab.required, hdf_default.hcb, and desktop SA profiles
if [ -f "$COMPAT/etc/psyche-init.cfg" ]; then
  /bin/busybox cp -f "$COMPAT/etc/psyche-init.cfg" "$ROOT/system/etc/init.cfg"
  /bin/busybox chmod 0644 "$ROOT/system/etc/init.cfg"
  log "Installed psyche-init.cfg -> /system/etc/init.cfg"
fi
if [ -f "$COMPAT/etc/psyche-hicar.cfg" ]; then
  /bin/busybox cp -f "$COMPAT/etc/psyche-hicar.cfg" "$ROOT/system/etc/init/psyche-hicar.cfg"
  /bin/busybox chmod 0644 "$ROOT/system/etc/init/psyche-hicar.cfg"
  log "Installed psyche-hicar.cfg -> /system/etc/init/psyche-hicar.cfg"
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

for prof in installs.json foundation.json device_manager.json msdp.json pasteboard_service.json locationhub.json powermgr.json; do
  if [ -f "$COMPAT/etc/$prof" ]; then
    /bin/busybox cp -f "$COMPAT/etc/$prof" "$ROOT/system/profile/$prof"
    /bin/busybox chmod 0644 "$ROOT/system/profile/$prof"
    log "Installed /system/profile/$prof"
  fi
done

# Layer 6c: Disable hmdfs (4.19 kernel has no hmdfs) + patch storage_mount_info.json (no sharefs / no MS_SHARED mount-bomb)
if [ -f "$COMPAT/etc/param/distributed_file.para" ] && [ -f "$ROOT/system/etc/param/distributed_file.para" ]; then
  /bin/busybox mount --bind "$COMPAT/etc/param/distributed_file.para" "$ROOT/system/etc/param/distributed_file.para" 2>>"$LOG" \
    && log "Bound distributed_file.para (hmdfs=false) OK"
fi
if [ -f "$COMPAT/etc/storage_mount_info.json" ] && [ -f "$ROOT/system/etc/storage_daemon/storage_mount_info.json" ]; then
  /bin/busybox mount --bind "$COMPAT/etc/storage_mount_info.json" "$ROOT/system/etc/storage_daemon/storage_mount_info.json" 2>>"$LOG" \
    && log "Bound patched storage_mount_info.json (check_mounted + no sharefs) OK"
fi
/bin/busybox mkdir -p "$ROOT/storage/media"
/bin/busybox chown 0:0 "$ROOT/storage/media"
/bin/busybox chmod 0711 "$ROOT/storage/media"

# Layer 8: Patch app sandboxes so SceneBoard and .hap apps can access /compat (Vulkan Turnip) & /dev/kgsl-3d0
for sb in appdata-sandbox.json appdata-sandbox-isolated.json; do
  if [ -f "$COMPAT/etc/sandbox/$sb" ] && [ -f "$ROOT/system/etc/sandbox/$sb" ]; then
    /bin/busybox mount --bind "$COMPAT/etc/sandbox/$sb" "$ROOT/system/etc/sandbox/$sb" 2>>"$LOG" \
      && log "Bound $sb (/compat + kgsl in app sandbox) OK"
  fi
done

# OLED panel backlight visible + writable by composer_host (gid 3036)
/bin/busybox chown 0:3036 /sys/class/backlight/panel0-backlight/brightness 2>/dev/null || true
/bin/busybox chmod 0666 /sys/class/backlight/panel0-backlight/brightness 2>/dev/null || true
echo 2048 > /sys/class/backlight/panel0-backlight/brightness 2>/dev/null || true

echo "# Physical userdata already mounted by psyche bootstrap; never format here." > "$ROOT/system/etc/fstab.required"
/bin/busybox chmod 0644 "$ROOT/system/etc/fstab.required"
/bin/busybox mkdir -p "$ROOT/system/etc/param"
echo "persist.init.debug.loglevel=0" > "$ROOT/system/etc/param/psyche_debug.para"
/bin/busybox chmod 0644 "$ROOT/system/etc/param/psyche_debug.para"

# 7. Mount selinuxfs & force SELINUX=permissive
/bin/busybox mkdir -p /sys/fs/selinux "$ROOT/sys/fs/selinux"
if /bin/busybox mount -t selinuxfs selinuxfs /sys/fs/selinux 2>>"$LOG"; then
  /bin/busybox mount --bind /sys/fs/selinux "$ROOT/sys/fs/selinux" 2>>"$LOG" || true
  echo 0 > /sys/fs/selinux/enforce 2>/dev/null || true
  log "Mounted selinuxfs (permissive) OK"
fi
if [ -f "$ROOT/system/etc/selinux/config" ]; then
  echo "SELINUX=permissive" > "$ROOT/system/etc/selinux/config"
  /bin/busybox chmod 0644 "$ROOT/system/etc/selinux/config"
fi

if [ -r /proc/cmdline ]; then
  CMDLINE="$(/bin/busybox cat /proc/cmdline)"
  echo "${CMDLINE} ohos.boot.hardware=psyche ohos.boot.selinux=permissive androidboot.selinux=permissive" > /hmos-ram/cmdline
  /bin/busybox chmod 0444 /hmos-ram/cmdline
  /bin/busybox mount --bind /hmos-ram/cmdline "$ROOT/proc/cmdline" 2>>"$LOG" \
    && log "Bound patched /proc/cmdline OK"
fi

# 8. Prepare /mnt (MS_SLAVE), /mnt/data (MS_SHARED), and separate MS_PRIVATE tmpfs on /mnt/user, /mnt/hmdfs, /storage
# Separate MS_PRIVATE mounts make a storage_daemon MS_SHARED bind-mount peer-group bomb mathematically impossible!
/bin/busybox mount --make-private "$ROOT/mnt" 2>/dev/null || true
/bin/busybox mount --make-private "$ROOT/storage" 2>/dev/null || true
/bin/busybox mkdir -p "$ROOT/mnt/data" "$ROOT/mnt/sandbox" "$ROOT/mnt/user" "$ROOT/mnt/hmdfs"
/bin/busybox mount -t tmpfs -o mode=0755,size=32m tmpfs "$ROOT/mnt/data" 2>>"$LOG" || true
/bin/busybox mount --make-shared "$ROOT/mnt/data" 2>/dev/null || true
/bin/busybox mount -t tmpfs -o mode=0755,size=16m tmpfs "$ROOT/mnt/user" 2>>"$LOG" || true
/bin/busybox mount --make-private "$ROOT/mnt/user" 2>/dev/null || true
/bin/busybox mount -t tmpfs -o mode=0755,size=16m tmpfs "$ROOT/mnt/hmdfs" 2>>"$LOG" || true
/bin/busybox mount --make-private "$ROOT/mnt/hmdfs" 2>/dev/null || true

# 9. Bind-mount Xiaomi 12X Display Composer VDI & Buffer Allocator VDI over Kirin vendor blobs
if [ -f "$COMPAT/lib64/libdisplay_composer_vdi_impl.z.so" ] && [ -f "$ROOT/vendor/lib64/libdisplay_composer_vdi_impl.z.so" ]; then
  /bin/busybox mount --bind "$COMPAT/lib64/libdisplay_composer_vdi_impl.z.so" "$ROOT/vendor/lib64/libdisplay_composer_vdi_impl.z.so" 2>>"$LOG" \
    && log "Bound libdisplay_composer_vdi_impl.z.so OK"
fi
if [ -f "$COMPAT/lib64/libdisplay_buffer_vdi_impl.z.so" ] && [ -f "$ROOT/vendor/lib64/passthrough/indirect/libdisplay_buffer_vdi_impl.z.so" ]; then
  /bin/busybox mount --bind "$COMPAT/lib64/libdisplay_buffer_vdi_impl.z.so" "$ROOT/vendor/lib64/passthrough/indirect/libdisplay_buffer_vdi_impl.z.so" 2>>"$LOG" \
    && log "Bound libdisplay_buffer_vdi_impl.z.so OK"
fi
if [ -f "$COMPAT/lib64/libhdi_product_vibrator_impl.z.so" ] && [ -f "$ROOT/vendor/lib64/libhdi_vibrator_impl.z.so" ]; then
  /bin/busybox mount --bind "$COMPAT/lib64/libhdi_product_vibrator_impl.z.so" "$ROOT/vendor/lib64/libhdi_vibrator_impl.z.so" 2>>"$LOG" \
    && log "Bound libhdi_product_vibrator_impl.z.so -> libhdi_vibrator_impl.z.so (aw8697 haptic) OK"
fi
if [ -f "$COMPAT/lib64/libhuks_hdi_service_1.2.z.so" ] && [ -f "$ROOT/vendor/lib64/passthrough/libhuks_hdi_service_1.2.z.so" ]; then
  /bin/busybox mount --bind "$COMPAT/lib64/libhuks_hdi_service_1.2.z.so" "$ROOT/vendor/lib64/passthrough/libhuks_hdi_service_1.2.z.so" 2>>"$LOG" \
    && log "Bound pure-software libhuks_hdi_service_1.2.z.so (OpenSSL HUKS SA:3510) OK"
fi
if [ -f "$COMPAT/lib64/libbt_vendor.z.so" ] && [ -f "$ROOT/vendor/lib64/libbt_vendor.z.so" ]; then
  /bin/busybox mount --bind "$COMPAT/lib64/libbt_vendor.z.so" "$ROOT/vendor/lib64/libbt_vendor.z.so" 2>>"$LOG" \
    && log "Bound libbt_vendor.z.so (QCA6390 H4 bridge adapter) OK"
fi
if [ -f "$COMPAT/lib64/libavc_encoder.z.so" ] && [ -f "$ROOT/system/lib64/libavc_encoder.z.so" ]; then
  /bin/busybox mount --bind "$COMPAT/lib64/libavc_encoder.z.so" "$ROOT/system/lib64/libavc_encoder.z.so" 2>>"$LOG" \
    && log "Bound patched libavc_encoder.z.so (4096x4096 HiCar cap) OK"
fi
if [ -f "$COMPAT/lib64/libdm.z.so" ] && [ -f "$ROOT/system/lib64/libdm.z.so" ]; then
  /bin/busybox mount --bind "$COMPAT/lib64/libdm.z.so" "$ROOT/system/lib64/libdm.z.so" 2>>"$LOG" \
    && log "Bound patched libdm.z.so (DPI >640 clamped to 360 for HiCar) OK"
fi

# 10. Bind-mount patched libvulkan.so (/compat/etc ICD search) + Mesa Turnip ICD over Kirin v500 ICD
if [ -f "$COMPAT/lib64/libvulkan.so" ] && [ -f "$ROOT/system/lib64/libvulkan.so" ]; then
  /bin/busybox mount --bind "$COMPAT/lib64/libvulkan.so" "$ROOT/system/lib64/libvulkan.so" 2>>"$LOG" \
    && log "Bound patched libvulkan.so (/compat/etc/vulkan/icd.d) OK"
fi
if [ -f "$COMPAT/share/vulkan/icd.d/freedreno_icd.aarch64.json" ] && [ -f "$ROOT/vendor/etc/vulkan/icd.d/vulkan_driver_v500.json" ]; then
  /bin/busybox mount --bind "$COMPAT/share/vulkan/icd.d/freedreno_icd.aarch64.json" "$ROOT/vendor/etc/vulkan/icd.d/vulkan_driver_v500.json" 2>>"$LOG" \
    && log "Bound freedreno_icd.aarch64.json -> vulkan_driver_v500.json OK"
fi

# 10a. Expose Qualcomm Adreno 650 GPU firmware (a650_sqe.fw, a650_gmu.bin, a650_zap.*) to KGSL
if [ -d "$COMPAT/firmware" ]; then
  echo -n /compat/firmware > /sys/module/firmware_class/parameters/path 2>/dev/null || true
  echo 1 > /sys/class/firmware/timeout 2>/dev/null || true
  if [ -d "$ROOT/vendor/firmware" ]; then
    /bin/busybox mount --bind "$COMPAT/firmware" "$ROOT/vendor/firmware" 2>>"$LOG" \
      && log "Bound /compat/firmware -> /vendor/firmware (Adreno 650 KGSL fw) OK"
  fi
fi

# 10b. CRITICAL (Layer 3): Bind-mount patched librender_service_base.z.so & librender_service.z.so
if [ -f "$COMPAT/lib64/librender_service_base.z.so" ] && [ -f "$ROOT/system/lib64/librender_service_base.z.so" ]; then
  /bin/busybox mount --bind "$COMPAT/lib64/librender_service_base.z.so" "$ROOT/system/lib64/librender_service_base.z.so" 2>>"$LOG" \
    && log "Bound patched librender_service_base.z.so (Vulkan 0x2000 + RGB 0x17 + TF_SYNC) OK"
fi
if [ -f "$COMPAT/lib64/librender_service.z.so" ] && [ -f "$ROOT/system/lib64/librender_service.z.so" ]; then
  /bin/busybox mount --bind "$COMPAT/lib64/librender_service.z.so" "$ROOT/system/lib64/librender_service.z.so" 2>>"$LOG" \
    && log "Bound patched librender_service.z.so (screen[0] BUILT_IN_TYPE) OK"
fi
if [ -f "$COMPAT/lib64/libdisplay_composer_service_1.5.z.so" ] && [ -f "$ROOT/vendor/lib64/libdisplay_composer_service_1.5.z.so" ]; then
  /bin/busybox mount --bind "$COMPAT/lib64/libdisplay_composer_service_1.5.z.so" "$ROOT/vendor/lib64/libdisplay_composer_service_1.5.z.so" 2>>"$LOG" \
    && log "Bound patched libdisplay_composer_service_1.5.z.so (present-fence FD leak fix) OK"
fi

# 10b2. CRITICAL (Anti-Freeze): Bind-mount non-blocking SA client libs so SceneBoard/apps never AppFreeze on missing optional SAs
if [ -f "$COMPAT/lib64/libsamgr_proxy.z.so" ] && [ -f "$ROOT/system/lib64/chipset-sdk-sp/libsamgr_proxy.z.so" ]; then
  /bin/busybox mount --bind "$COMPAT/lib64/libsamgr_proxy.z.so" "$ROOT/system/lib64/chipset-sdk-sp/libsamgr_proxy.z.so" 2>>"$LOG" \
    && log "Bound patched libsamgr_proxy.z.so (anti-freeze 50ms/0-retry) OK"
fi
if [ -f "$COMPAT/lib64/liblbsbase_module.z.so" ] && [ -f "$ROOT/system/lib64/liblbsbase_module.z.so" ]; then
  /bin/busybox mount --bind "$COMPAT/lib64/liblbsbase_module.z.so" "$ROOT/system/lib64/liblbsbase_module.z.so" 2>>"$LOG" \
    && log "Bound patched liblbsbase_module.z.so (anti-freeze 200ms) OK"
fi
if [ -f "$COMPAT/lib64/libaudio_policy_client.z.so" ] && [ -f "$ROOT/system/lib64/platformsdk/libaudio_policy_client.z.so" ]; then
  /bin/busybox mount --bind "$COMPAT/lib64/libaudio_policy_client.z.so" "$ROOT/system/lib64/platformsdk/libaudio_policy_client.z.so" 2>>"$LOG" \
    && log "Bound patched libaudio_policy_client.z.so (CheckSystemAbility) OK"
fi
if [ -f "$COMPAT/lib64/libaudio_policy_service.z.so" ] && [ -f "$ROOT/system/lib64/libaudio_policy_service.z.so" ]; then
  /bin/busybox mount --bind "$COMPAT/lib64/libaudio_policy_service.z.so" "$ROOT/system/lib64/libaudio_policy_service.z.so" 2>>"$LOG" \
    && log "Bound patched libaudio_policy_service.z.so (HDI wait 25->2) OK"
fi
if [ -f "$COMPAT/etc/display_manager_config.xml" ] && [ -f "$ROOT/sys_prod/etc/window/resources/display_manager_config.xml" ]; then
  /bin/busybox mount --bind "$COMPAT/etc/display_manager_config.xml" "$ROOT/sys_prod/etc/window/resources/display_manager_config.xml" 2>>"$LOG" \
    && log "Bound Xiaomi 12X display_manager_config.xml (440dpi + center punch-hole) OK"
fi
# Normal screen timeout enabled (do not override DisplayOffTime to 1 hour)
if [ -f "$COMPAT/etc/wifi_manager_service.json" ] && [ -f "$ROOT/system/profile/wifi_manager_service.json" ]; then
  /bin/busybox mount --bind "$COMPAT/etc/wifi_manager_service.json" "$ROOT/system/profile/wifi_manager_service.json" 2>>"$LOG" \
    && log "Bound eager wifi_manager_service.json OK"
fi
if [ -f "$COMPAT/etc/param/ohos.para" ] && [ -f "$ROOT/system/etc/param/ohos.para" ]; then
  /bin/busybox mount --bind "$COMPAT/etc/param/ohos.para" "$ROOT/system/etc/param/ohos.para" 2>>"$LOG" \
    && log "Bound Xiaomi 12X ohos.para (2112123AC / Snapdragon 870 / 8 GB RAM) OK"
fi
if [ -f "$COMPAT/lib64/libstorage_manager.z.so" ] && [ -f "$ROOT/system/lib64/libstorage_manager.z.so" ]; then
  /bin/busybox mount --bind "$COMPAT/lib64/libstorage_manager.z.so" "$ROOT/system/lib64/libstorage_manager.z.so" 2>>"$LOG" \
    && log "Bound patched libstorage_manager.z.so (64 GiB -> exact 64 GB) OK"
fi
if [ -f "$COMPAT/bin/nwebspawn" ] && [ -f "$ROOT/system/bin/nwebspawn" ]; then
  /bin/busybox mount --bind "$COMPAT/bin/nwebspawn" "$ROOT/system/bin/nwebspawn" 2>>"$LOG" \
    && log "Bound patched nwebspawn (strip CLONE_NEWPID for 4.19 kernel) OK"
fi
if [ -f /sys/class/wlan/wlan/dev ] && [ ! -e "$ROOT/dev/wlan" ]; then
  wdev="$(/bin/busybox cat /sys/class/wlan/wlan/dev 2>/dev/null)"
  if [ -n "$wdev" ]; then
    /bin/busybox mknod "$ROOT/dev/wlan" c "${wdev%:*}" "${wdev#*:}" 2>>"$LOG" || true
    /bin/busybox chmod 0666 "$ROOT/dev/wlan" 2>/dev/null || true
    log "Created /dev/wlan ($wdev) OK"
  fi
fi

# 10c. Bind-mount development-mode libcode_sign_utils.z.so (no kernel fsverity on 4.19)
if [ -f "$COMPAT/lib64/libcode_sign_utils.z.so" ] && [ -f "$ROOT/system/lib64/libcode_sign_utils.z.so" ]; then
  /bin/busybox mount --bind "$COMPAT/lib64/libcode_sign_utils.z.so" "$ROOT/system/lib64/libcode_sign_utils.z.so" 2>>"$LOG" \
    && log "Bound libcode_sign_utils.z.so OK"
fi

# 10d. Bind-mount no-TEE database crypt libs (redirect HUKS -> /compat/lib64/libdbkeys.so)
for dbl in librelational_store_crypt.z.so libkv_store_crypt.z.so libdistributeddatasvcfwk.z.so; do
  if [ -f "$COMPAT/lib64/$dbl" ] && [ -f "$ROOT/system/lib64/$dbl" ]; then
    /bin/busybox mount --bind "$COMPAT/lib64/$dbl" "$ROOT/system/lib64/$dbl" 2>>"$LOG" \
      && log "Bound $dbl -> libdbkeys.so OK"
  fi
done
/bin/busybox mkdir -p "$ROOT/data/service/el1/public/database/.sheng-dbkeys"
/bin/busybox chmod 0711 "$ROOT/data/service/el1/public/database/.sheng-dbkeys"
if [ -f "$ROOT/system/etc/passwd" ]; then
  while IFS=: read -r uname upass uuid ugid urest; do
    case "$uuid" in ""|*[!0-9]*) continue;; esac
    [ "$uuid" -lt 10000 ] || continue
    /bin/busybox mkdir -p "$ROOT/data/service/el1/public/database/.sheng-dbkeys/$uuid"
    /bin/busybox chown "$uuid:$ugid" "$ROOT/data/service/el1/public/database/.sheng-dbkeys/$uuid" 2>/dev/null || true
    /bin/busybox chmod 0700 "$ROOT/data/service/el1/public/database/.sheng-dbkeys/$uuid" 2>/dev/null || true
  done < "$ROOT/system/etc/passwd"
fi

# 11. Prepare persistent HarmonyOS /data directory skeleton + render_service/Mesa diagnostic logs
for d in \
  service/el0/access_token service/el0/render_service service/el0/startup/init \
  service/el1/public service/el1/startup/parameters service/el2 service/el3 service/el4 service/el5 \
  chipset/el1/public/userauth chipset/el1/public/pinauth chipset/el2 chipset/el3 chipset/el4 chipset/el5 \
  app/el1 app/el2 app/el3 app/el4 app/el5 \
  misc/el1 misc/el2 misc/el3 misc/el4 misc/el5 \
  log/hilog log/dict local/tmp samgr system/RTShaderCache storage/el1/bundle storage/el2/base; do
  /bin/busybox mkdir -p "$ROOT/data/$d"
done
/bin/busybox mkdir -p "$ROOT/data/local/tmp/sheng-capture" "$ROOT/data/local/tmp/psyche-capture"
/bin/busybox chown 2000:2000 "$ROOT/data/local/tmp/sheng-capture" "$ROOT/data/local/tmp/psyche-capture" 2>/dev/null || true
/bin/busybox chmod 0755 "$ROOT/data/local" "$ROOT/data/local/tmp" "$ROOT/data/local/tmp/sheng-capture" "$ROOT/data/local/tmp/psyche-capture" 2>/dev/null || true
/bin/busybox touch "$ROOT/data/local/tmp/sheng-gpu-owner-cleanup"
/bin/busybox chmod 0644 "$ROOT/data/local/tmp/sheng-gpu-owner-cleanup" 2>/dev/null || true
for rlog in "$ROOT/data/local/tmp/sheng-render-stderr.txt" "$ROOT/data/local/tmp/sheng-mesa.txt"; do
  : > "$rlog"
  /bin/busybox chown 1003:1003 "$rlog" 2>/dev/null || true
  /bin/busybox chmod 0666 "$rlog" 2>/dev/null || true
done
: > "$ROOT/data/local/tmp/sheng-composer-metrics.txt"
/bin/busybox chown 3036:3036 "$ROOT/data/local/tmp/sheng-composer-metrics.txt" 2>/dev/null || true
/bin/busybox chmod 0640 "$ROOT/data/local/tmp/sheng-composer-metrics.txt" 2>/dev/null || true
: > "$ROOT/data/local/tmp/sheng-brightness-stderr.txt"
/bin/busybox chown 5528:5528 "$ROOT/data/local/tmp/sheng-brightness-stderr.txt" 2>/dev/null || true
/bin/busybox chmod 0644 "$ROOT/data/local/tmp/sheng-brightness-stderr.txt" 2>/dev/null || true
: > "$ROOT/data/local/tmp/sheng-wifi-category-v134.txt"
/bin/busybox chmod 0666 "$ROOT/data/local/tmp/sheng-wifi-category-v134.txt" 2>/dev/null || true
: > "$ROOT/data/local/tmp/sheng-battery-hdi.txt"
/bin/busybox chown 3025:3025 "$ROOT/data/local/tmp/sheng-battery-hdi.txt" 2>/dev/null || true
/bin/busybox chmod 0666 "$ROOT/data/local/tmp/sheng-battery-hdi.txt" 2>/dev/null || true
: > "$ROOT/data/local/tmp/sheng-audio-host.txt"
/bin/busybox chown 3127:3127 "$ROOT/data/local/tmp/sheng-audio-host.txt" 2>/dev/null || true
/bin/busybox chmod 0666 "$ROOT/data/local/tmp/sheng-audio-host.txt" 2>/dev/null || true
: > "$ROOT/data/local/tmp/sheng-audio-server.txt"
/bin/busybox chown 1041:1000 "$ROOT/data/local/tmp/sheng-audio-server.txt" 2>/dev/null || true
/bin/busybox chmod 0666 "$ROOT/data/local/tmp/sheng-audio-server.txt" 2>/dev/null || true
/bin/busybox mkdir -p "$ROOT/data/service/el0/battery"
/bin/busybox chown 3025:3025 "$ROOT/data/service/el0/battery" 2>/dev/null || true
/bin/busybox chmod 0770 "$ROOT/data/service/el0/battery" 2>/dev/null || true

log "=== psyche-compat Stage 3 overlay setup finished ==="
/bin/busybox sync
