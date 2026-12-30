#!/compat/bin/busybox sh
# Dynamic USB ConfigFS mode switcher + HiCar AOA(160)->NCM trigger + hot-replug watchdog:
#   - Watches sys.usb.config vs sys.usb.state and switches ConfigFS gadget cleanly:
#       * aoa / accessory : VID 0x18d1 PID 0x2d00, accessory.gs0 (AOA 2.0)
#       * ncm / ncm_hdc   : VID 0x12d1 PID 0x107e, ncm.gs0 (+ ffs.hdc + acm.gs0 for ncm_hdc),
#                           renames usb0 -> ncm0 and brings ncm0 UP for softbus_server
#       * default/none/mtp: VID 0x12d1 PID 0x107e (HUAWEI CMM-AL00), mtp.gs0 + acm.gs0
#   - Detects Huawei HiCar wired handshake (AOA string index 160 / 0xA0 in dmesg) and
#     switches to pure NCM mode (ncm0 UP), then auto-restores default mode on cable unplug.

B=/compat/bin/busybox
P=/system/bin/param
G=/sys/kernel/config/usb_gadget/g1
LOG=/data/local/tmp/usb-rebind.log
PIDFILE=/tmp/psyche-usb-rebind-main.pid
UDC=$($B ls /sys/class/udc 2>/dev/null | $B head -n 1)
[ -z "$UDC" ] && exit 0

# Single-instance guard so wrapper respawns never run two switchers concurrently
if [ -f "$PIDFILE" ]; then
  oldpid=$($B cat "$PIDFILE" 2>/dev/null)
  if [ -n "$oldpid" ] && [ "$oldpid" != "$$" ] && [ -d "/proc/$oldpid" ]; then
    exit 0
  fi
fi
echo "$$" > "$PIDFILE"

log() {
  t=$($B cut -d' ' -f1 /proc/uptime)
  echo "$t $*" >> "$LOG"
}

ensure_acc_node() {
  if [ ! -e /dev/usb_accessory ] && [ -r /sys/class/misc/usb_accessory/dev ]; then
    adev=$($B cat /sys/class/misc/usb_accessory/dev 2>/dev/null)
    [ -n "$adev" ] && $B mknod /dev/usb_accessory c "${adev%:*}" "${adev#*:}" 2>/dev/null || true
  fi
  [ -e /dev/usb_accessory ] && $B chmod 0666 /dev/usb_accessory 2>/dev/null || true
}

start_ncm0_dhcp() {
  $B pkill -9 -f "udhcpd /tmp/ncm0-udhcpd.conf" 2>/dev/null || true
  $B touch /tmp/ncm0.leases 2>/dev/null || true
  cat > /tmp/ncm0-udhcpd.conf <<'EOF'
interface ncm0
start 192.168.43.2
end 192.168.43.50
lease_file /tmp/ncm0.leases
option subnet 255.255.255.0
option router 192.168.43.1
option lease 3600
EOF
  $B udhcpd /tmp/ncm0-udhcpd.conf 2>>"$LOG" || true
  log "started udhcpd on ncm0 (192.168.43.1/24)"
}

stop_ncm0_dhcp() {
  $B pkill -9 -f "udhcpd /tmp/ncm0-udhcpd.conf" 2>/dev/null || true
}

configure_ncm0() {
  $B ip -4 addr flush dev ncm0 2>/dev/null || true
  $B ip addr add 192.168.43.1/24 dev ncm0 2>>"$LOG" || true
  $B ip link set ncm0 up 2>>"$LOG" || true
  start_ncm0_dhcp
}

ensure_ncm0_up() {
  i=0
  while [ "$i" -lt 25 ]; do
    if [ -d /sys/class/net/ncm0 ]; then
      configure_ncm0
      return 0
    fi
    if [ -d /sys/class/net/usb0 ]; then
      $B ip link set usb0 down 2>>"$LOG" || true
      $B ip link set usb0 name ncm0 2>>"$LOG" || true
      configure_ncm0
      log "renamed usb0 -> ncm0 (192.168.43.1/24) and brought UP"
      return 0
    fi
    i=$((i+1))
    $B usleep 100000
  done
  log "WARN: neither usb0 nor ncm0 appeared after NCM bind"
  return 1
}

clear_c1_links() {
  $B rm -f "$G/configs/c.1/acm.gs0" \
           "$G/configs/c.1/mtp.gs0" \
           "$G/configs/c.1/ffs.hdc" \
           "$G/configs/c.1/ncm.gs0" \
           "$G/configs/c.1/accessory.gs0" 2>/dev/null || true
}

apply_config() {
  cfg="$1"
  log "switch sys.usb.config -> '$cfg'"

  echo "" > "$G/UDC" 2>>"$LOG" || true
  $B usleep 150000
  clear_c1_links

  case "$cfg" in
    aoa|accessory|aoa_hdc)
      [ -d "$G/functions/accessory.gs0" ] || $B mkdir -p "$G/functions/accessory.gs0" 2>>"$LOG" || true
      ensure_acc_node
      [ -d "$G/os_desc" ] && echo 0 > "$G/os_desc/use" 2>/dev/null || true
      echo 0x18d1 > "$G/idVendor" 2>/dev/null || true
      if [ "$cfg" = "aoa_hdc" ] && [ -e /dev/usb-ffs/hdc/ep1 ]; then
        echo 0x2d01 > "$G/idProduct" 2>/dev/null || true
      else
        echo 0x2d00 > "$G/idProduct" 2>/dev/null || true
      fi
      echo 0x00 > "$G/bDeviceClass" 2>/dev/null || true
      echo 0x00 > "$G/bDeviceSubClass" 2>/dev/null || true
      echo 0x00 > "$G/bDeviceProtocol" 2>/dev/null || true
      echo "aoa" > "$G/configs/c.1/strings/0x409/configuration" 2>/dev/null || true
      $B ln -s "$G/functions/accessory.gs0" "$G/configs/c.1/accessory.gs0" 2>>"$LOG" || true
      if [ "$cfg" = "aoa_hdc" ] && [ -e /dev/usb-ffs/hdc/ep1 ]; then
        $B ln -s "$G/functions/ffs.hdc" "$G/configs/c.1/ffs.hdc" 2>>"$LOG" || true
      fi
      echo "$UDC" > "$G/UDC" 2>>"$LOG" || true
      ensure_acc_node
      $P set sys.usb.state "$cfg" 2>/dev/null || true
      log "bound AOA ($cfg): $(ls "$G/configs/c.1/" | $B tr '\n' ' ')"
      ;;

    ncm|ncm_hdc)
      [ -d "$G/functions/ncm.gs0" ] || $B mkdir -p "$G/functions/ncm.gs0" 2>>"$LOG" || true
      [ -d "$G/os_desc" ] && echo 0 > "$G/os_desc/use" 2>/dev/null || true
      echo 0x12d1 > "$G/idVendor" 2>/dev/null || true
      echo 0x107e > "$G/idProduct" 2>/dev/null || true
      echo 0xEF > "$G/bDeviceClass" 2>/dev/null || true
      echo 0x02 > "$G/bDeviceSubClass" 2>/dev/null || true
      echo 0x01 > "$G/bDeviceProtocol" 2>/dev/null || true
      echo "HUAWEI" > "$G/strings/0x409/manufacturer" 2>/dev/null || true
      echo "CMM-AL00" > "$G/strings/0x409/product" 2>/dev/null || true
      echo "$cfg" > "$G/configs/c.1/strings/0x409/configuration" 2>/dev/null || true
      $B ln -s "$G/functions/ncm.gs0" "$G/configs/c.1/ncm.gs0" 2>>"$LOG" || true
      if [ "$cfg" = "ncm_hdc" ]; then
        [ -e /dev/usb-ffs/hdc/ep1 ] && $B ln -s "$G/functions/ffs.hdc" "$G/configs/c.1/ffs.hdc" 2>>"$LOG" || true
        [ -d "$G/functions/acm.gs0" ] && $B ln -s "$G/functions/acm.gs0" "$G/configs/c.1/acm.gs0" 2>>"$LOG" || true
      fi
      if echo "$UDC" > "$G/UDC" 2>>"$LOG"; then
        ensure_ncm0_up
      else
        log "NCM bind failed; retrying pure ncm.gs0"
        clear_c1_links
        $B ln -s "$G/functions/ncm.gs0" "$G/configs/c.1/ncm.gs0" 2>>"$LOG" || true
        echo "$UDC" > "$G/UDC" 2>>"$LOG" || true
        ensure_ncm0_up
      fi
      $P set sys.usb.state "$cfg" 2>/dev/null || true
      log "bound NCM ($cfg): $(ls "$G/configs/c.1/" | $B tr '\n' ' ')"
      ;;

    *)
      # Default composite: Huawei MTP PID 0x107e (NOT 0x5000 HDC debug PID)
      stop_ncm0_dhcp
      echo 0x12d1 > "$G/idVendor" 2>/dev/null || true
      echo 0x107e > "$G/idProduct" 2>/dev/null || true
      echo 0xEF > "$G/bDeviceClass" 2>/dev/null || true
      echo 0x02 > "$G/bDeviceSubClass" 2>/dev/null || true
      echo 0x01 > "$G/bDeviceProtocol" 2>/dev/null || true
      echo "HUAWEI" > "$G/strings/0x409/manufacturer" 2>/dev/null || true
      echo "CMM-AL00" > "$G/strings/0x409/product" 2>/dev/null || true
      echo "mtp" > "$G/configs/c.1/strings/0x409/configuration" 2>/dev/null || true
      [ -d "$G/os_desc" ] && echo 1 > "$G/os_desc/use" 2>/dev/null || true
      [ -d "$G/functions/mtp.gs0" ] && $B ln -s "$G/functions/mtp.gs0" "$G/configs/c.1/mtp.gs0" 2>>"$LOG" || true
      case "$cfg" in
        *hdc*)
          [ -e /dev/usb-ffs/hdc/ep1 ] && [ -d "$G/functions/ffs.hdc" ] && $B ln -s "$G/functions/ffs.hdc" "$G/configs/c.1/ffs.hdc" 2>>"$LOG" || true
          ;;
      esac
      [ -d "$G/functions/acm.gs0" ] && $B ln -s "$G/functions/acm.gs0" "$G/configs/c.1/acm.gs0" 2>>"$LOG" || true
      if ! echo "$UDC" > "$G/UDC" 2>>"$LOG"; then
        $B rm -f "$G/configs/c.1/ffs.hdc" 2>/dev/null || true
        echo "$UDC" > "$G/UDC" 2>>"$LOG" || true
      fi
      $P set sys.usb.state "$cfg" 2>/dev/null || true
      log "bound default ($cfg): $(ls "$G/configs/c.1/" | $B tr '\n' ' ')"
      ;;
  esac
}

LAST_AOA160=$(dmesg 2>/dev/null | $B grep -c "unknown accessory string index 160")
DISCONN_TICKS=0
log "watchdog started (pid=$$, last_aoa160=$LAST_AOA160)"

while true; do
  if [ -d "/sys/class/udc/$UDC" ] && [ -d "$G" ]; then
    # 1) Detect Huawei HiCar wired AOA index 160 (0xA0) trigger -> switch to pure NCM
    cur_aoa160=$(dmesg 2>/dev/null | $B grep -c "unknown accessory string index 160")
    if [ -n "$cur_aoa160" ] && [ "$cur_aoa160" -gt "$LAST_AOA160" ]; then
      LAST_AOA160="$cur_aoa160"
      DISCONN_TICKS=0
      log "HiCar AOA index 160 detected (#$cur_aoa160) -> switching to ncm"
      $P set sys.usb.config ncm 2>/dev/null || true
    fi

    # 2) Apply sys.usb.config changes
    cfg=$($P get sys.usb.config 2>/dev/null | $B tr -d ' \r\n')
    st=$($P get sys.usb.state 2>/dev/null | $B tr -d ' \r\n')
    if [ -n "$cfg" ] && [ "$cfg" != "$st" ]; then
      apply_config "$cfg"
      DISCONN_TICKS=0
    else
      # 3) Hot-replug UDC watchdog
      u=$($B cat "$G/UDC" 2>/dev/null)
      if [ -z "$u" ]; then
        s=$($B cat "/sys/class/udc/$UDC/state" 2>/dev/null)
        log "rebind $UDC (state=$s)"
        echo "$UDC" > "$G/UDC" 2>> "$LOG"
      fi

      # 4) Auto-restore default mode if cable is unplugged while in ncm/aoa mode (>3s)
      if [ "$st" = "ncm" ] || [ "$st" = "aoa" ]; then
        ast=$($B cat /sys/devices/virtual/android_usb/android0/state 2>/dev/null)
        if [ "$ast" = "DISCONNECTED" ]; then
          DISCONN_TICKS=$((DISCONN_TICKS + 1))
          if [ "$DISCONN_TICKS" -ge 6 ]; then
            log "USB DISCONNECTED in $st mode -> restoring default none"
            DISCONN_TICKS=0
            $P set sys.usb.config none 2>/dev/null || true
          fi
        else
          DISCONN_TICKS=0
        fi
      fi
    fi

    # 5) Catch late usb0 -> ncm0 rename if kernel creates usb0 asynchronously
    if [ -d /sys/class/net/usb0 ] && [ ! -d /sys/class/net/ncm0 ]; then
      $B ip link set usb0 down 2>/dev/null || true
      $B ip link set usb0 name ncm0 2>/dev/null || true
      configure_ncm0
      log "late-renamed usb0 -> ncm0 (192.168.43.1/24)"
    fi
  fi
  $B usleep 500000
done
