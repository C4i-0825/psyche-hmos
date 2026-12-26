#!/compat/bin/busybox sh
# Boot Xiaomi 12X (psyche) SM8250 SLPI + sscrpcd + HarmonyOS Navigation Sensor HDI
B=/compat/bin/busybox
P=/system/bin/param
LOG=/data/local/tmp/psyche-sensors.log
ROOT=/data/service/el1/public/psyche_sensors/root
PERSIST_CACHE=/data/service/el1/public/psyche_sensors/sensors

log() { echo "[psyche-sensors] $*" >> "$LOG"; }
: > "$LOG"
log "Starting SM8250 SLPI + sscrpcd + Sensor HDI..."

# 1) Create FastRPC char devices and /dev/sdsprpc-smd symlink
if [ ! -e /dev/adsprpc-smd ] && [ -f /sys/class/fastrpc/adsprpc-smd/dev ]; then
  d="$($B cat /sys/class/fastrpc/adsprpc-smd/dev 2>/dev/null)"
  [ -n "$d" ] && $B mknod /dev/adsprpc-smd c "${d%:*}" "${d#*:}" 2>/dev/null && $B chmod 0666 /dev/adsprpc-smd
fi
if [ ! -e /dev/adsprpc-smd-secure ] && [ -f /sys/class/fastrpc/adsprpc-smd-secure/dev ]; then
  d="$($B cat /sys/class/fastrpc/adsprpc-smd-secure/dev 2>/dev/null)"
  [ -n "$d" ] && $B mknod /dev/adsprpc-smd-secure c "${d%:*}" "${d#*:}" 2>/dev/null && $B chmod 0666 /dev/adsprpc-smd-secure
fi
[ -e /dev/adsprpc-smd ] && $B ln -sf /dev/adsprpc-smd /dev/sdsprpc-smd 2>/dev/null || true

# 2) Boot SLPI subsystem (subsys7)
if [ -f /compat/firmware/slpi.mdt ] && [ -e /sys/kernel/boot_slpi/boot ]; then
  for d in /sys/bus/msm_subsys/devices/subsys*; do
    [ "$($B cat "$d/name" 2>/dev/null)" = "slpi" ] && echo related > "$d/restart_level" 2>/dev/null || true
  done
  echo 1 > /sys/kernel/boot_slpi/boot 2>>"$LOG" || true
  i=0
  while [ "$i" -lt 8 ]; do
    st="$($B cat /sys/bus/msm_subsys/devices/subsys7/state 2>/dev/null)"
    [ "$st" = "ONLINE" ] && break
    i=$((i+1)); $B usleep 500000
  done
  log "SLPI state=$(cat /sys/bus/msm_subsys/devices/subsys7/state 2>/dev/null)"
fi

# 3) Mount minimal sscrpcd chroot and start sscrpcd sensorspd
if [ -x "$ROOT/vendor/bin/sscrpcd" ] && [ -d "$PERSIST_CACHE" ]; then
  $B mkdir -p "$ROOT/dev" "$ROOT/proc" "$ROOT/sys" "$ROOT/mnt/vendor/persist/sensors" "$ROOT/vendor/lib/rfsa/adsp"
  $B grep -q " $ROOT/dev " /proc/mounts 2>/dev/null || $B mount --bind /dev "$ROOT/dev" 2>>"$LOG" || true
  $B grep -q " $ROOT/proc " /proc/mounts 2>/dev/null || $B mount --bind /proc "$ROOT/proc" 2>>"$LOG" || true
  $B grep -q " $ROOT/sys " /proc/mounts 2>/dev/null || $B mount --bind /sys "$ROOT/sys" 2>>"$LOG" || true
  $B grep -q " $ROOT/mnt/vendor/persist/sensors " /proc/mounts 2>/dev/null || $B mount --bind "$PERSIST_CACHE" "$ROOT/mnt/vendor/persist/sensors" 2>>"$LOG" || true
  $B grep -q " $ROOT/vendor/lib/rfsa/adsp " /proc/mounts 2>/dev/null || $B mount --bind "$ROOT/dsp/sdsp" "$ROOT/vendor/lib/rfsa/adsp" 2>>"$LOG" || true

  if ! $B ps -ef 2>/dev/null | $B grep -q "sscrpcd sensorspd"; then
    $B setsid env LD_LIBRARY_PATH=/vendor/lib64:/system/lib64 LD_PRELOAD=/vendor/lib64/libsensor_log_stderr.so \
      $B chroot "$ROOT" /system/bin/linker64 /vendor/bin/sscrpcd sensorspd >/data/local/tmp/sscrpcd.log 2>&1 </dev/null &
    log "Started sscrpcd sensorspd"
    $B sleep 2
  fi
fi

# 4) Start HarmonyOS Navigation Sensor HDI publisher (SA:3601 backend)
if ! $B pidof psyche_sensor_hdi_publisher >/dev/null 2>&1; then
  $B setsid env LD_LIBRARY_PATH=/compat/lib64:/vendor/lib64:/system/lib64:/system/lib64/chipset-sdk:/system/lib64/chipset-sdk-sp:/system/lib64/platformsdk \
    /compat/bin/psyche_sensor_hdi_publisher /compat/lib64/libsensor_interface_service_3.1.z.so --serve \
    >/data/local/tmp/sensor_hdi.log 2>&1 </dev/null &
  log "Started psyche_sensor_hdi_publisher"
fi
i=0
while [ "$i" -lt 16 ]; do
  r="$($P get bootevent.psyche_sensor_hdi.ready 2>/dev/null)"
  case "$r" in *true*) break;; esac
  i=$((i+1)); $B usleep 500000
done
log "Sensor HDI ready=$($P get bootevent.psyche_sensor_hdi.ready 2>/dev/null)"
