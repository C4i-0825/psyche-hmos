#!/compat/bin/busybox sh
# Xiaomi 12X (psyche) HarmonyOS NEXT staged desktop bring-up script
# Includes locationhub + media_service + av_session + av_codec + powermgr + anti-freeze SA libs
B=/compat/bin/busybox
P=/system/bin/param
tlog() { echo "[$($B cut -d' ' -f1 /proc/uptime)] $*" >> /data/local/tmp/psyche-desktop.log; }
rm -f /data/local/tmp/psyche-desktop.log
tlog "start"

echo "[psyche-desktop] Holding USB wakelock so COM6 ttyGS0 stays responsive across screen off/on..."
echo psyche_usb > /sys/power/wake_lock 2>/dev/null || true

echo "[psyche-desktop] Waiting for hilogd & hdf_devmgr..."
i=0
while [ ! -S /dev/unix/socket/hilogInput ] && [ "$i" -lt 30 ]; do
  i=$((i+1)); $B sleep 1
done

echo "[psyche-desktop] Starting coredeps + storaged..."
$P set psyche.debug.start.coredeps true
$P set psyche.debug.start.storaged true
$B sleep 2

echo "[psyche-desktop] Initializing main user storage..."
/system/bin/sdc filecrypt init_main_user 2>&1 || true

# Start QRTR Name Service + QCA6390 firmware & qcacld-3.0 EARLY in parallel with UI bring-up
# so wlan0 is UP before wifi_manager_service and BEFORE netmanager/foundation query SA:1120/1124/1126.
if [ -e /sys/kernel/cnss/fs_ready ]; then
  echo "[psyche-desktop] Starting QRTR Name Service (psyche_qrtr_ns) + QCA6390 WLAN firmware load..."
  if [ -x /compat/bin/psyche_qrtr_ns ] && ! $B pidof psyche_qrtr_ns >/dev/null 2>&1; then
    $B setsid /compat/bin/psyche_qrtr_ns >/data/local/tmp/psyche-qrtr-ns.log 2>&1 </dev/null &
    $B sleep 1
  fi
  echo 1 > /sys/kernel/cnss/fs_ready 2>/dev/null || true
  if [ -f /sys/class/wlan/wlan/dev ] && [ ! -e /dev/wlan ]; then
    wdev="$($B cat /sys/class/wlan/wlan/dev 2>/dev/null)"
    [ -n "$wdev" ] && $B mknod /dev/wlan c "${wdev%:*}" "${wdev#*:}" && $B chmod 0666 /dev/wlan
  fi
  if [ -e /dev/wlan ]; then
    echo "[psyche-desktop] Powering on built-in qcacld-3.0 driver (echo ON > /dev/wlan)..."
    ($B timeout 25 $B sh -c 'sleep 2; printf ON > /dev/wlan' >/data/local/tmp/psyche-wlan-on.log 2>&1) &
  fi
fi

echo "[psyche-desktop] Starting tqftpserv (QRTR TFTP service 0x1000) for SDX55M modem..."
if [ -x /compat/bin/psyche_tqftpserv ] && ! $B pidof psyche_tqftpserv >/dev/null 2>&1; then
  $B setsid /compat/bin/psyche_tqftpserv >/dev/null 2>&1 </dev/null &
fi

echo "[psyche-desktop] Starting psyche_pd_mapper + booting SM8250 ADSP in background (so render_service starts before 30s regulator cleanup)..."
if [ -x /compat/bin/psyche_pd_mapper ] && [ -d /compat/firmware/pd-maps ] && ! $B pidof psyche_pd_mapper >/dev/null 2>&1; then
  $B setsid /compat/bin/psyche_pd_mapper --maps-dir /compat/firmware/pd-maps >/data/local/tmp/pd-mapper.log 2>&1 </dev/null &
fi
if [ -e /sys/kernel/boot_adsp/boot ] && [ -f /compat/firmware/adsp.mdt ]; then
  (
    $B sleep 1
    echo 1 > /sys/kernel/boot_adsp/boot 2>/dev/null || true
    i=0
    while ! $B grep -q "kona-mtp-snd-card" /proc/asound/cards 2>/dev/null && [ "$i" -lt 6 ]; do
      i=$((i+1)); $B sleep 1
    done
    if ! $B grep -q "kona-mtp-snd-card" /proc/asound/cards 2>/dev/null && [ -e /sys/kernel/boot_adsp/ssr ]; then
      for d in /sys/bus/msm_subsys/devices/subsys*; do
        [ "$($B cat "$d/name" 2>/dev/null)" = "adsp" ] && echo related > "$d/restart_level" 2>/dev/null || true
      done
      echo 1 > /sys/kernel/boot_adsp/ssr 2>/dev/null || true
      i=0
      while ! $B grep -q "kona-mtp-snd-card" /proc/asound/cards 2>/dev/null && [ "$i" -lt 8 ]; do
        i=$((i+1)); $B sleep 1
      done
    fi
    if $B grep -q "kona-mtp-snd-card" /proc/asound/cards 2>/dev/null; then
      $B mkdir -p /dev/snd
      for f in /sys/class/sound/*/dev; do
        [ -f "$f" ] || continue
        n="$($B basename "$($B dirname "$f")")"
        d="$($B cat "$f" 2>/dev/null)"
        [ -n "$d" ] && $B mknod "/dev/snd/$n" c "${d%:*}" "${d#*:}" 2>/dev/null || true
      done
      $B chmod 0666 /dev/snd/* 2>/dev/null || true
    fi
  ) >/data/local/tmp/psyche-adsp-boot.log 2>&1 &
fi

echo "[psyche-desktop] Creating /dev/rtc0 node if missing (PM8150 RTC)..."
if [ ! -e /dev/rtc0 ] && [ -f /sys/class/rtc/rtc0/dev ]; then
  rdev="$($B cat /sys/class/rtc/rtc0/dev 2>/dev/null)"
  [ -n "$rdev" ] && $B mknod /dev/rtc0 c "${rdev%:*}" "${rdev#*:}" 2>/dev/null && $B chmod 0666 /dev/rtc0
fi

echo "[psyche-desktop] Starting audio_host (Audio HDI) + battery_hdi (Battery HDI) + useriam_hdi (UserAuth 4.1 + PinAuth 3.0)..."
$P set psyche.debug.start.audiohost true
$P set psyche.debug.start.battery true
$P set psyche.debug.start.useriam_hdi true
if [ -x /compat/bin/psyche_sdx55_boot ] && [ -f /compat/firmware/sdx55m/sbl1.mbn ]; then
  echo "[psyche-desktop] Starting SDX55M modem daemon (real hardware GPS/GNSS via QMI_LOC)..."
  /compat/bin/psyche_sdx55_boot --daemon > /data/local/tmp/sdx55_boot.log 2>&1 &
fi
$B sleep 2

echo "[psyche-desktop] Starting uideps (memmgr, time, pasteboard, msdp, ime, locationhub, media, av, i18n) + core services..."
$P set psyche.debug.start.uideps true
for g in devmgr storage kvdata huks useriam account installs appspawn theme wallpaper ui render touch; do
  $P set "psyche.debug.start.$g" true
done

echo "[psyche-desktop] Waiting for render_service ready (up to 12s)..."
i=0
while [ "$i" -lt 12 ]; do
  rsr="$($P get bootevent.renderservice.ready 2>/dev/null)"
  case "$rsr" in *true*) break;; esac
  i=$((i+1)); $B sleep 1
done

echo "[psyche-desktop] Starting powermgr early (SA:3301 + SA:3302 Battery + SA:3308 DisplayPowerMgr) for bootanimation..."
$P set psyche.debug.start.powermgr true
i=0
while [ "$i" -lt 15 ]; do
  /compat/bin/native_sa_check 3301 >/dev/null 2>&1 && /compat/bin/native_sa_check 3302 >/dev/null 2>&1 && /compat/bin/native_sa_check 3308 >/dev/null 2>&1 && break
  i=$((i+1)); $B sleep 1
done

echo "[psyche-desktop] Waiting for media_service (SA:3002) + av_codec_service (SA:3011)..."
i=0
while [ "$i" -lt 10 ]; do
  /compat/bin/native_sa_check 3002 >/dev/null 2>&1 && /compat/bin/native_sa_check 3011 >/dev/null 2>&1 && break
  i=$((i+1)); $B sleep 1
done

echo "[psyche-desktop] Waking logical display for early UI bring-up..."
$P set psyche.debug.display.wake true
# Wait until DSI actually leaves DPMS Off: starting bootanimation while the panel is
# still off makes it exit before drawing a frame (observed 2026-12-26 cold boot).
i=0
while [ "$i" -lt 16 ]; do
  dpms="$($B cat /sys/class/drm/card0-DSI-1/dpms 2>/dev/null)"
  [ "$dpms" = "On" ] && break
  i=$((i+1)); $B usleep 500000
done
echo 1600 > /sys/class/backlight/panel0-backlight/brightness 2>/dev/null || true
tlog "early display wake requested"
# NOTE: bootanimation is NOT started here. On cold boot the panel/DSI is not truly
# scanning out yet at this point (frames play invisibly and the video ends on a black
# holding surface). It is started once at the desktop+audio-ready point below, which
# is verified visible on real hardware, then stopped after the full 8.02s video.

if [ -e /sys/kernel/cnss/fs_ready ]; then
  echo "[psyche-desktop] Waiting for QCA6390 wlan0 netdev (up to 22s)..."
  i=0
  while [ ! -e /sys/class/net/wlan0 ] && [ "$i" -lt 22 ]; do
    i=$((i+1)); $B sleep 1
  done
  if [ -e /sys/class/net/wlan0 ]; then
    $B ip link set wlan0 up 2>/dev/null || true
    echo "[psyche-desktop] wlan0 UP! Starting HarmonyOS Wi-Fi stack (wifi_host + wpa_host + wifi_manager_service) BEFORE netstack..."
  else
    echo "[psyche-desktop] wlan0 not up yet; starting Wi-Fi stack anyway..."
  fi
  $P set psyche.debug.start.wifi true
  i=0
  while [ "$i" -lt 6 ]; do
    /compat/bin/native_sa_check 1120 >/dev/null 2>&1 && /compat/bin/native_sa_check 1124 >/dev/null 2>&1 && /compat/bin/native_sa_check 1126 >/dev/null 2>&1 && break
    i=$((i+1)); $B sleep 1
  done
fi

echo "[psyche-desktop] Starting netstack (netsysnative + netmanager)..."
$P set psyche.debug.start.netstack true

echo "[psyche-desktop] Starting foundation (BMS + AMS + WMS + CES + SceneBoard)..."
$P set psyche.debug.start.screen true

echo "[psyche-desktop] Waiting for WMS / LockScreen ready (up to 35s)..."
i=0
while [ "$i" -lt 35 ]; do
  wms="$($P get bootevent.wms.ready 2>/dev/null)"
  lck="$($P get bootevent.lockscreen.ready 2>/dev/null)"
  case "$wms$lck" in *true*) break;; esac
  i=$((i+1)); $B sleep 1
done

echo "[psyche-desktop] Waking logical display via powermgr (power-shell wakeup -> SCBScreenLock)..."
$P set psyche.debug.display.wake true
$B sleep 2
echo 1600 > /sys/class/backlight/panel0-backlight/brightness 2>/dev/null || true

echo "[psyche-desktop] Starting audio_server + web + aw8697 crisp haptics (keeping normal lockscreen UI)..."
$P set psyche.debug.start.audio true
$B sleep 2
i=0
while [ "$i" -lt 10 ]; do
  $B pidof audio_server >/dev/null 2>&1 && break
  i=$((i+1)); $B usleep 300000
done

# Desktop + audio are ready and the panel is genuinely awake: this is the verified-visible
# point for bootanimation. The video is 8.02s; after it ends naturally bootanimation keeps
# a black fullscreen surface alive, so we stop it explicitly just before the end to fall
# straight back to the lockscreen/desktop.
tlog "wms=$wms lck=$lck dpms=$($B cat /sys/class/drm/card0-DSI-1/dpms 2>/dev/null) bl=$($B cat /sys/class/backlight/panel0-backlight/brightness 2>/dev/null)"
$P set psyche.debug.start.bootanim false
$B usleep 300000
$P set psyche.debug.start.bootanim true
i=0
while [ "$i" -lt 25 ]; do
  $B pidof bootanimation >/dev/null 2>&1 && break
  i=$((i+1)); $B usleep 100000
done
tlog "bootanim started after ${i}00ms"
if $B pidof bootanimation >/dev/null 2>&1; then
  $B sleep 7
  $B usleep 700000
fi
$P set psyche.debug.start.bootanim false
$B sleep 1
tlog "bootanim stopped dpms=$($B cat /sys/class/drm/card0-DSI-1/dpms 2>/dev/null) bl=$($B cat /sys/class/backlight/panel0-backlight/brightness 2>/dev/null)"
if [ -d /data/service/el1/public/cert_manager_service ]; then
  $B chown -R 3515:3515 /data/service/el1/public/cert_manager_service 2>/dev/null || true
fi
$P set psyche.debug.start.web true
$B sleep 2
echo "[psyche-desktop] Starting DCM (SA:65866) + HuaweiID (SA:65926)..."
$B mkdir -p /data/service/el1/public/device_cert_manager_server /data/service/el1/public/huaweiid 2>/dev/null || true
$B chown 3562:3562 /data/service/el1/public/device_cert_manager_server 2>/dev/null || true
$B chmod 0700 /data/service/el1/public/device_cert_manager_server 2>/dev/null || true
$B chown 7008:7008 /data/service/el1/public/huaweiid 2>/dev/null || true
$B chmod 0710 /data/service/el1/public/huaweiid 2>/dev/null || true
$P set psyche.debug.start.dcm true 2>/dev/null || true
$P set psyche.debug.start.huaweiid true 2>/dev/null || true
if [ -f /compat/firmware/aw8697_haptic.bin ] && [ -w /sys/devices/platform/soc/a8c000.i2c/i2c-2/2-005a/ram_update ]; then
  echo 1 > /sys/devices/platform/soc/a8c000.i2c/i2c-2/2-005a/ram_update 2>/dev/null || true
fi
$P set psyche.debug.start.vibrator_hdi true
if [ -x /compat/bin/psyche-start-sensors.sh ]; then
  echo "[psyche-desktop] Starting SM8250 SLPI + sscrpcd + Navigation Sensor HDI..."
  /compat/bin/psyche-start-sensors.sh
fi
if [ -x /compat/bin/psyche-xtra-refresh.sh ]; then
  /compat/bin/psyche-xtra-refresh.sh &
fi
$B sleep 2
$P set psyche.debug.start.vibrator true
$P set bootevent.boot.completed true
$B sleep 2
echo "[psyche-desktop] Preparing Bluetooth identity/dirs/mpxx parameter..."
$B mkdir -p /data/vendor/bluetooth /data/log/bt /data/service/el2/public/bluetooth /data/service/el1/public/fcm 2>/dev/null || true
$B chown 1002:1002 /data/log/bt /data/service/el2/public/bluetooth 2>/dev/null || true
$B chmod 0770 /data/service/el2/public/bluetooth 2>/dev/null || true
$B chown 7035:7035 /data/service/el1/public/fcm 2>/dev/null || true
$B chmod 0700 /data/service/el1/public/fcm 2>/dev/null || true
$B chown 3021:1002 /data/vendor/bluetooth 2>/dev/null || true
$B chmod 0770 /data/vendor/bluetooth 2>/dev/null || true
if [ ! -s /data/vendor/bluetooth/btmac.txt ]; then
  echo "92:63:50:82:58:12" > /data/vendor/bluetooth/btmac.txt
  $B chown 3021:1002 /data/vendor/bluetooth/btmac.txt 2>/dev/null || true
  $B chmod 0660 /data/vendor/bluetooth/btmac.txt 2>/dev/null || true
fi
$P set vendor.setup_mpxx_dir_mode success 2>/dev/null || true

echo "[psyche-desktop] Starting composite USB (USB+TCP hdcd + MTP + ACM) + QCA6390 Bluetooth (SA:1130)..."
if [ -x /compat/bin/psyche-usb-setup.sh ]; then
  /compat/bin/psyche-usb-setup.sh &
else
  $P set psyche.debug.start.hdcd true
fi
: > /data/local/tmp/sheng-bluetooth-hdi.txt
$B chmod 0666 /data/local/tmp/sheng-bluetooth-hdi.txt
$P set psyche.debug.start.bluetooth true
$B sleep 2
echo "[psyche-desktop] Starting HiCar stack (chba0 dummy, softbus_server, deviceauth, car_distributed_engine, dmsdp, cast_engine, sharing)..."
$B chmod 1777 /data/local/tmp 2>/dev/null || true
ip link add chba0 type dummy 2>/dev/null || true
ip link set chba0 address fe:00:c3:42:cc:e7 2>/dev/null || true
ip link set chba0 up 2>/dev/null || true
$P set psyche.debug.start.hicar true
$B sleep 3
if ! /compat/bin/native_sa_check 4802 >/dev/null 2>&1; then
  $B kill $($B pidof device_manager 2>/dev/null) 2>/dev/null || true
  $B sleep 1
  $P set psyche.debug.start.devmgr false 2>/dev/null || true
  $P set psyche.debug.start.devmgr true 2>/dev/null || true
fi
$B sleep 1
echo "[psyche-desktop] Starting CollaborationFwk + deviceprofile + usb_service..."
$P set psyche.debug.start.collab true
$B sleep 2
# Refresh IME process after SceneBoard is up so softKeyboard1 binds a valid WMS session
$B kill $($B pidof com.huawei.hmos.inputmethod:inputMethod 2>/dev/null) 2>/dev/null || true

echo "[psyche-desktop] Capturing live framebuffer snapshot..."
$P set psyche.debug.start.capture true
$B sleep 2

echo "[psyche-desktop] === Wake & Unlock Logs ==="
$B cat /data/local/tmp/sheng-capture/powermgr-wake-*.txt 2>&1 | $B tail -n 10
$B cat /data/local/tmp/sheng-capture/unlock-request.txt 2>&1 | $B tail -n 10
echo "[psyche-desktop] === Snapshot Size ==="
$B ls -la /data/local/tmp/psyche-capture/display0.jpeg 2>&1
echo "[psyche-desktop] === RenderService RSTree Summary ==="
/compat/bin/native_sa_dump 10 /tmp/rs_tree.txt RSTree >/dev/null 2>&1
$B grep -E "LOGICAL_DISPLAY_NODE|SURFACE_NODE|allMainAndLeashSurfaces_|ChildrenIndex" /tmp/rs_tree.txt 2>&1 | $B head -n 30
echo "[psyche-desktop] === WMS Windows ==="
/compat/bin/native_sa_dump 4606 /tmp/wms.txt -a >/dev/null 2>&1
$B head -n 35 /tmp/wms.txt 2>&1
echo "[psyche-desktop] === Boot Events ==="
for e in bootevent.samgr.ready bootevent.hdf_devmgr.ready bootevent.composer_host.ready bootevent.renderservice.ready bootevent.appspawn.started bootevent.account.ready bootevent.appfwk.ready bootevent.wms.ready bootevent.bms.main.bundles.ready bootevent.lockscreen.ready bootevent.launcher.ready; do
  echo -n "$e="; $P get "$e" 2>&1
done
echo "[psyche-desktop] === Running UI Services & SceneBoard ==="
$B ps | $B grep -E "powermgr|render_service|composer_host|sceneboard|foundation|locationhub|media_service|av_session|av_codec|msdp|pasteboard|inputmethod|memmgr|time_service|com\." | $B grep -v grep
