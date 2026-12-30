#!/compat/bin/busybox sh
# Full composite USB setup for Xiaomi 12X (psyche) HarmonyOS NEXT:
#   - FunctionFS HDC (/dev/usb-ffs/hdc) -> USB hdc shell / file / install
#   - MTP (/dev/mtp_usb)                -> Windows MTP File Transfer
#   - CDC-ACM (/dev/ttyGS0)             -> COM rescue serial console (auto-recovers on rebind)
# Also preserves USB OTG host capability when a host/OTG adapter is connected.

B=/compat/bin/busybox
P=/system/bin/param
LOG=/data/local/tmp/psyche-usb.log

log() {
  echo "[psyche-usb] $*" >> "$LOG"
}

: > "$LOG"
log "Starting composite USB setup..."

# Ensure configfs is mounted at both /sys/kernel/config and /config
CFG=/sys/kernel/config
$B mkdir -p /sys/kernel/config /config
if [ ! -d "$CFG/usb_gadget" ]; then
  $B mount -t configfs none "$CFG" 2>>"$LOG" || true
fi
if [ ! -d /config/usb_gadget ] && [ -d "$CFG/usb_gadget" ]; then
  $B mount --bind "$CFG" /config 2>>"$LOG" || true
fi

UDC="$($B ls /sys/class/udc 2>/dev/null | $B head -n 1)"
if [ -z "$UDC" ] || [ ! -d "$CFG/usb_gadget" ]; then
  log "ERROR: UDC=${UDC:-NONE} or configfs unavailable"
  exit 1
fi
log "UDC=$UDC"

G="$CFG/usb_gadget/g1"
$B mkdir -p "$G" "$G/strings/0x409" "$G/configs/c.1/strings/0x409"

# 1) Create FunctionFS /dev/usb-ffs/hdc for USB hdcd
$B mkdir -p "$G/functions/ffs.hdc" 2>>"$LOG" || true
$B mkdir -p /dev/usb-ffs/hdc
if ! $B grep -q "/dev/usb-ffs/hdc " /proc/mounts 2>/dev/null; then
  $B mount -t functionfs -o uid=2000,gid=2000,mode=0770 hdc /dev/usb-ffs/hdc 2>>"$LOG" || \
  $B mount -t functionfs hdc /dev/usb-ffs/hdc 2>>"$LOG" || true
fi
$B chown -R 2000:2000 /dev/usb-ffs/hdc 2>/dev/null || true
$B chmod 0777 /dev/usb-ffs /dev/usb-ffs/hdc 2>/dev/null || true
$B chmod 0666 /dev/usb-ffs/hdc/ep0 2>/dev/null || true

# 2) Create MTP, ACM, AOA (accessory), and NCM functions (for wired HiCar + Windows COM/MTP)
$B mkdir -p "$G/functions/mtp.gs0" 2>>"$LOG" || true
$B mkdir -p "$G/functions/acm.gs0" 2>>"$LOG" || true
$B mkdir -p "$G/functions/accessory.gs0" 2>>"$LOG" || true
$B mkdir -p "$G/functions/ncm.gs0" 2>>"$LOG" || true

# Create /dev/usb_accessory node if missing and set permissions (needed by usb_device_interface_service)
if [ ! -e /dev/usb_accessory ] && [ -r /sys/class/misc/usb_accessory/dev ]; then
  adev="$($B cat /sys/class/misc/usb_accessory/dev 2>/dev/null)"
  [ -n "$adev" ] && $B mknod /dev/usb_accessory c "${adev%:*}" "${adev#*:}" 2>/dev/null || true
fi
[ -e /dev/usb_accessory ] && $B chmod 0666 /dev/usb_accessory 2>/dev/null || true

# 3) Keep TCP HDC available, disable USB HDC by default so wired HiCar does not block on "USB debugging enabled"
$P set persist.hdc.port 5555 2>/dev/null || true
$P set persist.hdc.mode tcp 2>/dev/null || true
$P set persist.hdc.mode.tcp enable 2>/dev/null || true
$P set persist.hdc.mode.usb disable 2>/dev/null || true
$P set persist.hdc.control true 2>/dev/null || true
$P set persist.hdc.control.shell true 2>/dev/null || true
$P set persist.hdc.control.file true 2>/dev/null || true
$P set persist.hdc.control.fport true 2>/dev/null || true
$P set persist.sys.usb.config none 2>/dev/null || true
FFS_READY=0
log "USB HDC disabled by default for HiCar compatibility (TCP HDC + COM8 ACM remain active)"

# 4) Reconfigure gadget g1 cleanly as IAD Composite Device (Huawei VID 0x12d1)
echo "" > "$G/UDC" 2>>"$LOG" || true
$B usleep 250000

echo 0x12d1 > "$G/idVendor" 2>/dev/null || true
echo 0x107e > "$G/idProduct" 2>/dev/null || true
echo 0x0200 > "$G/bcdUSB" 2>/dev/null || true
echo 0xEF > "$G/bDeviceClass" 2>/dev/null || true
echo 0x02 > "$G/bDeviceSubClass" 2>/dev/null || true
echo 0x01 > "$G/bDeviceProtocol" 2>/dev/null || true

echo "7467981d" > "$G/strings/0x409/serialnumber" 2>/dev/null || true
echo "HUAWEI" > "$G/strings/0x409/manufacturer" 2>/dev/null || true
echo "CMM-AL00" > "$G/strings/0x409/product" 2>/dev/null || true
echo "mtp" > "$G/configs/c.1/strings/0x409/configuration" 2>/dev/null || true
echo 500 > "$G/configs/c.1/MaxPower" 2>/dev/null || true

# Enable Windows OS descriptors for automatic MTP/WinUSB detection
if [ -d "$G/os_desc" ]; then
  echo 1 > "$G/os_desc/use" 2>/dev/null || true
  echo 0x1 > "$G/os_desc/b_vendor_code" 2>/dev/null || true
  echo "MSFT100" > "$G/os_desc/qw_sign" 2>/dev/null || true
  $B rm -f "$G/os_desc/c.1" 2>/dev/null || true
  $B ln -s "$G/configs/c.1" "$G/os_desc/c.1" 2>/dev/null || true
fi

# Clean old function symlinks in configs/c.1
$B rm -f "$G/configs/c.1/acm.gs0" "$G/configs/c.1/mtp.gs0" "$G/configs/c.1/ffs.hdc" 2>/dev/null || true

# Link functions: MTP + HDC (if EP0 ready) + ACM (always for COM serial shell)
[ -d "$G/functions/mtp.gs0" ] && $B ln -s "$G/functions/mtp.gs0" "$G/configs/c.1/mtp.gs0" 2>>"$LOG" || true
if [ "$FFS_READY" = "1" ] && [ -d "$G/functions/ffs.hdc" ]; then
  $B ln -s "$G/functions/ffs.hdc" "$G/configs/c.1/ffs.hdc" 2>>"$LOG" || true
fi
[ -d "$G/functions/acm.gs0" ] && $B ln -s "$G/functions/acm.gs0" "$G/configs/c.1/acm.gs0" 2>>"$LOG" || true

# Bind UDC; if composite with ffs.hdc fails, fall back cleanly to mtp+acm so COM is never lost
if echo "$UDC" > "$G/UDC" 2>>"$LOG"; then
  log "Composite USB bound OK: $(ls "$G/configs/c.1/" | $B tr '\n' ' ')"
else
  log "Composite bind failed; falling back to mtp+acm..."
  $B rm -f "$G/configs/c.1/ffs.hdc" 2>/dev/null || true
  if echo "$UDC" > "$G/UDC" 2>>"$LOG"; then
    log "Fallback mtp+acm bound OK"
  else
    $B rm -f "$G/configs/c.1/mtp.gs0" 2>/dev/null || true
    echo "$UDC" > "$G/UDC" 2>>"$LOG" || true
    log "Fallback acm-only bound"
  fi
fi

# Refresh any stale ttyGS0 shell/loop and spawn ONE clean in-root /dev/ttyGS0 respawn loop
$B usleep 300000
if [ -f /tmp/psyche-ttygs0-loop.pid ]; then
  oldloop="$($B cat /tmp/psyche-ttygs0-loop.pid 2>/dev/null)"
  [ -n "$oldloop" ] && $B kill -KILL "$oldloop" 2>/dev/null || true
  $B rm -f /tmp/psyche-ttygs0-loop.pid
fi
for pdir in /proc/[0-9]*; do
  pid="${pdir#/proc/}"
  [ "$pid" = "$$" ] && continue
  fd0="$($B readlink "$pdir/fd/0" 2>/dev/null)"
  case "$fd0" in
    *ttyGS0*)
      log "Stopping stale ttyGS0 shell pid=$pid"
      $B kill -HUP "$pid" 2>/dev/null || true
      $B kill -KILL "$pid" 2>/dev/null || true
      ;;
  esac
done

(
  while true; do
    if [ -c /dev/ttyGS0 ]; then
      /compat/bin/busybox setsid /compat/bin/busybox cttyhack /compat/bin/busybox sh </dev/ttyGS0 >/dev/ttyGS0 2>&1
    fi
    /compat/bin/busybox sleep 1
  done
) >/dev/null 2>&1 &
echo $! > /tmp/psyche-ttygs0-loop.pid
log "Spawned fresh single in-root ttyGS0 shell loop (pid=$!)"

# Create /dev/mtp_usb node if missing and set permissions
if [ ! -e /dev/mtp_usb ] && [ -r /sys/class/misc/mtp_usb/dev ]; then
  mdev="$($B cat /sys/class/misc/mtp_usb/dev 2>/dev/null)"
  [ -n "$mdev" ] && $B mknod /dev/mtp_usb c "${mdev%:*}" "${mdev#*:}" 2>/dev/null || true
fi
[ -e /dev/mtp_usb ] && $B chmod 0666 /dev/mtp_usb 2>/dev/null || true

# Publish USB controller/config/state params for usb_service + UsbDeviceImpl
# Note: persist.sys.usb.config MUST be "none" (in UsbDeviceImpl::configMap) so
# UsbdFunction::currentFuncs_ initializes to USB_FUNCTION_NONE instead of USB_FUNCTION_HDC!
$P set sys.usb.controller "$UDC" 2>/dev/null || true
$P set sys.usb.config none 2>/dev/null || true
$P set sys.usb.state none 2>/dev/null || true

# Start USB HDI publisher (usb_device_interface_service + usb_port_interface_service + AOA uevent listener)
if [ -x /compat/bin/psyche_usb_hdi_publisher ]; then
  $B pkill -9 -f psyche_usb_hdi_publisher 2>/dev/null || true
  /compat/bin/psyche_usb_hdi_publisher > /data/log/psyche_usb_hdi.log 2>&1 </dev/null &
  log "Started psyche_usb_hdi_publisher (pid=$!)"
fi

log "Done. UDC=$(cat "$G/UDC" 2>/dev/null)"

# Start USB rebind watchdog: on USB unplug the OS clears gadget UDC, so this
# re-binds UDC when it becomes empty so re-plug enumerates without a reboot.
if [ -f /tmp/psyche-usb-rebind.pid ]; then
  oldrb="$($B cat /tmp/psyche-usb-rebind.pid 2>/dev/null)"
  [ -n "$oldrb" ] && $B kill -KILL "$oldrb" 2>/dev/null || true
  $B rm -f /tmp/psyche-usb-rebind.pid
fi
if [ -f /compat/bin/psyche-usb-rebind.sh ]; then
  ( while true; do
      $B sh /compat/bin/psyche-usb-rebind.sh
      $B sleep 1
    done ) >/dev/null 2>&1 </dev/null &
  echo $! > /tmp/psyche-usb-rebind.pid
  log "Started USB rebind watchdog (pid=$!)"
fi
