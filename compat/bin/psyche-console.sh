#!/compat/bin/busybox sh
# Live root shell on USB CDC-ACM (/dev/ttyGS0 -> COM6) inside HarmonyOS NEXT PID 1
cd /
export PATH=/compat/bin:/system/bin:/vendor/bin:/bin:/sbin
while true; do
  if [ -c /dev/ttyGS0 ]; then
    /compat/bin/busybox setsid /compat/bin/busybox cttyhack /compat/bin/busybox sh </dev/ttyGS0 >/dev/ttyGS0 2>&1
  fi
  /compat/bin/busybox sleep 1
done
