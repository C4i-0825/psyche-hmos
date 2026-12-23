#!/compat/bin/busybox sh
# Xiaomi 12X (psyche) HarmonyOS NEXT staged desktop bring-up script
B=/compat/bin/busybox
P=/system/bin/param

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

echo "[psyche-desktop] Starting devmgr, storage, kvdata, huks, account, installs, appspawn, theme, wallpaper, ui..."
for g in devmgr storage kvdata huks account installs appspawn theme wallpaper ui; do
  $P set "psyche.debug.start.$g" true
done
$B sleep 4

echo "[psyche-desktop] Starting render_service + touch..."
$P set psyche.debug.start.render true
$P set psyche.debug.start.touch true
$B sleep 3

echo "[psyche-desktop] Starting foundation (BMS + AMS + WMS + SceneBoard)..."
$P set psyche.debug.start.screen true
$B sleep 5

echo "[psyche-desktop] Waking display..."
$P set psyche.debug.display.wake true
echo 2400 > /sys/class/backlight/panel0-backlight/brightness 2>/dev/null || true

echo "[psyche-desktop] === Running Services ==="
$B ps | $B grep -v "\["
echo "[psyche-desktop] === Boot Events ==="
for e in bootevent.samgr.ready bootevent.hdf_devmgr.ready bootevent.composer_host.ready bootevent.renderservice.ready bootevent.appspawn.started bootevent.account.ready bootevent.appfwk.ready bootevent.wms.ready bootevent.bms.main.bundles.ready bootevent.lockscreen.ready bootevent.launcher.ready; do
  echo -n "$e="; $P get "$e" 2>&1
done
