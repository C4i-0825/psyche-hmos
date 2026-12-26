#!/compat/bin/busybox sh
# Keep the composite USB gadget bound: on USB disconnect the OS usb layer
# clears gadget UDC (observed 2026-12-26: state=not attached, udc empty 1s
# after unplug), so re-binding on VBUS insert is needed for hot-replug.
G=/sys/kernel/config/usb_gadget/g1
LOG=/data/local/tmp/usb-rebind.log
UDC=$(/compat/bin/busybox ls /sys/class/udc 2>/dev/null | /compat/bin/busybox head -n 1)
[ -z "$UDC" ] && exit 0
while true; do
  if [ -d "/sys/class/udc/$UDC" ] && [ -d "$G" ]; then
    u=$(/compat/bin/busybox cat "$G/UDC" 2>/dev/null)
    if [ -z "$u" ]; then
      t=$(/compat/bin/busybox cut -d' ' -f1 /proc/uptime)
      s=$(/compat/bin/busybox cat "/sys/class/udc/$UDC/state" 2>/dev/null)
      echo "$t rebind $UDC (state=$s)" >> "$LOG"
      echo "$UDC" > "$G/UDC" 2>> "$LOG"
    fi
  fi
  /compat/bin/busybox sleep 1
done
