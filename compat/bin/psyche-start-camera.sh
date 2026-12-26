#!/system/bin/sh
# Start Xiaomi 12X (psyche) Rear Camera stack for HarmonyOS NEXT:
#   1. Ensure camera/CVP/synx /dev nodes exist
#   2. Mount Android system_a + vendor_a strictly read-only into /data/service/el1/public/psyche_camroot
#   3. Start psyche_camx_daemon (CamX HAL3 IMX766 rear camera -> shared memory NV21)
#   4. Start psyche_camera_hdi_publisher (OHOS ICameraHost V1.0 "camera_service")
#   5. Start SA:3008 (sa_main /system/profile/camera_service.json)

set -u

LOG=/data/log/psyche_camera.log
IPC=/data/service/el1/public/psyche_cam_ipc
R=/data/service/el1/public/psyche_camroot

mkdir -p /data/log "$IPC" "$R"
chmod 0777 "$IPC"

echo "[psyche-cam] === starting camera stack ===" >> "$LOG"

# 1. Ensure V4L2 / media / cvp / synx_device nodes
for n in /sys/class/video4linux/*; do
    [ -f "$n/dev" ] || continue
    bn=$(basename "$n")
    dv=$(cat "$n/dev")
    [ -e "/dev/$bn" ] || mknod "/dev/$bn" c "${dv%:*}" "${dv#*:}" 2>/dev/null
    chmod 0666 "/dev/$bn" 2>/dev/null
done
for n in /sys/bus/media/devices/media*; do
    [ -f "$n/dev" ] || continue
    bn=$(basename "$n")
    dv=$(cat "$n/dev")
    [ -e "/dev/$bn" ] || mknod "/dev/$bn" c "${dv%:*}" "${dv#*:}" 2>/dev/null
    chmod 0666 "/dev/$bn" 2>/dev/null
done
if [ -f /sys/class/cvp/cvp/dev ]; then
    dv=$(cat /sys/class/cvp/cvp/dev)
    [ -e /dev/cvp ] || mknod /dev/cvp c "${dv%:*}" "${dv#*:}" 2>/dev/null
    chmod 0666 /dev/cvp 2>/dev/null
fi
if [ -f /sys/class/synx_device/synx_device/dev ]; then
    dv=$(cat /sys/class/synx_device/synx_device/dev)
    [ -e /dev/synx_device ] || mknod /dev/synx_device c "${dv%:*}" "${dv#*:}" 2>/dev/null
    chmod 0666 /dev/synx_device 2>/dev/null
fi

# 2. Setup read-only bionic chroot for CamX HAL3 (zero disk copy)
mkdir -p "$R/system_mnt" "$R/vendor" "$R/dev" "$R/proc" "$R/sys" \
         "$R/data/vendor/camera" "$R/mnt/vendor/persist" "$R/tmp" \
         "$R/system" "$R/compat/firmware" "$R/ipc"

if ! mountpoint -q "$R/vendor" 2>/dev/null; then
    L5=$(cat /sys/block/loop5/dev)
    L6=$(cat /sys/block/loop6/dev)
    [ -e /tmp/cam_lp5 ] || mknod /tmp/cam_lp5 b "${L5%:*}" "${L5#*:}" 2>/dev/null
    [ -e /tmp/cam_lp6 ] || mknod /tmp/cam_lp6 b "${L6%:*}" "${L6#*:}" 2>/dev/null
    [ -e /tmp/cam_sda29 ] || mknod /tmp/cam_sda29 b 259 13 2>/dev/null
    /compat/bin/busybox losetup -r -o 4478468096 /tmp/cam_lp5 /tmp/cam_sda29 2>/dev/null || true
    mount -t ext4 -o ro,noload /tmp/cam_lp5 "$R/system_mnt" 2>> "$LOG" || true
    mount --bind "$R/system_mnt/system" "$R/system" 2>> "$LOG" || true
    /compat/bin/busybox losetup -r -o 7054819328 /tmp/cam_lp6 /tmp/cam_sda29 2>/dev/null || true
    mount -t ext4 -o ro,noload /tmp/cam_lp6 "$R/vendor" 2>> "$LOG" || true
    mount --bind /compat/firmware "$R/compat/firmware" 2>> "$LOG" || true
    mount --bind /dev "$R/dev" 2>> "$LOG" || true
    mount --bind /dev/binderfs "$R/dev/binderfs" 2>> "$LOG" || true
    mount --bind /proc "$R/proc" 2>> "$LOG" || true
    mount --bind /sys "$R/sys" 2>> "$LOG" || true
    mount --bind "$IPC" "$R/ipc" 2>> "$LOG" || true
fi

cp -f /compat/bin/psyche_camx_daemon "$R/tmp/psyche_camx_daemon"
cp -f /compat/lib64/libcamx_prop_shim.so "$R/tmp/libcamx_prop_shim.so"
chmod 0755 "$R/tmp/psyche_camx_daemon" "$R/tmp/libcamx_prop_shim.so"

# 3. Start psyche_camx_daemon if not running
if ! pgrep -f psyche_camx_daemon >/dev/null 2>&1; then
    env LD_PRELOAD=/tmp/libcamx_prop_shim.so \
        LD_LIBRARY_PATH=/vendor/lib64:/vendor/lib64/hw:/vendor/lib64/camera:/system/lib64:/system/lib64/bootstrap:/system/lib64/vndk-sp-29:/system/lib64/vndk-29:/system/lib64/vndk-sp-30:/system/lib64/vndk-30 \
        chroot "$R" /system/bin/bootstrap/linker64 /tmp/psyche_camx_daemon >> "$LOG" 2>&1 &
    echo "[psyche-cam] started psyche_camx_daemon pid=$!" >> "$LOG"
fi

# 4. Start psyche_camera_hdi_publisher if not running
if ! pgrep -f psyche_camera_hdi_publisher >/dev/null 2>&1; then
    /compat/bin/psyche_camera_hdi_publisher >> "$LOG" 2>&1 &
    echo "[psyche-cam] started psyche_camera_hdi_publisher pid=$!" >> "$LOG"
    sleep 1
fi

# 5. Start SA:3008 camera_service via init (with real cameraserver UID + native access_token)
if ! pgrep -f "camera_service" >/dev/null 2>&1; then
    mkdir -p /data/service/el1/public/camera_service
    chown 1047:1047 /data/service/el1/public/camera_service 2>/dev/null || true
    chmod 0770 /data/service/el1/public/camera_service
    /system/bin/param set psyche.debug.start.camera true 2>> "$LOG" || true
    echo "[psyche-cam] requested init start camera_service" >> "$LOG"
fi
