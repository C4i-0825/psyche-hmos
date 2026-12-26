#!/compat/bin/busybox sh
# Auto-refresh Qualcomm XTRA3 ephemeris (/compat/firmware/xtra3grc.bin) when Wi-Fi is online
# and cached file is missing or older than 3 days (259200s). Uses built-in /system/bin/openssl.
B=/compat/bin/busybox
OUT=/compat/firmware/xtra3grc.bin
STAMP=/data/local/tmp/xtra3_last_epoch
LOG=/data/local/tmp/xtra3-refresh.log
TMP_RAW=/tmp/xtra3_raw.bin
TMP_BODY=/tmp/xtra3_body.bin

log() { echo "[xtra3] $*" >> "$LOG"; }
: > "$LOG"

FORCE=0
[ "${1:-}" = "--force" ] && FORCE=1

NOW="$(/system/bin/toybox date +%s 2>/dev/null || echo 0)"
LAST=0
[ -f "$STAMP" ] && LAST="$($B cat "$STAMP" 2>/dev/null || echo 0)"
AGE=$((NOW - LAST))

if [ "$FORCE" != "1" ] && [ -s "$OUT" ] && [ "$NOW" -gt 1700000000 ] && [ "$LAST" -gt 1700000000 ] && [ "$AGE" -lt 259200 ]; then
  log "Cached $OUT is fresh (age=${AGE}s < 259200s), skipping download."
  exit 0
fi

# Wait up to 45s for wlan0 to get an IPv4 address
i=0
while [ "$i" -lt 15 ]; do
  if $B ip addr show wlan0 2>/dev/null | $B grep -q "inet "; then
    break
  fi
  i=$((i+1)); $B sleep 3
done

if ! $B ip addr show wlan0 2>/dev/null | $B grep -q "inet "; then
  log "wlan0 has no IPv4 address; skipping XTRA3 refresh."
  exit 0
fi

download_from() {
  host="$1"
  $B rm -f "$TMP_RAW" "$TMP_BODY"
  (
    printf 'GET /xtra3grc.bin HTTP/1.0\r\nHost: %s\r\nUser-Agent: Qualcomm-XTRA/3.0\r\nConnection: close\r\n\r\n' "$host"
    $B sleep 8
  ) | /system/bin/openssl s_client -quiet -connect "${host}:443" -servername "$host" > "$TMP_RAW" 2>>"$LOG" || true

  if ! $B head -n 1 "$TMP_RAW" 2>/dev/null | $B grep -q "200 OK"; then
    log "Host $host did not return HTTP 200 OK"
    return 1
  fi

  # Strip HTTP header (split on first \r\n\r\n)
  HDR_BYTES="$($B awk 'BEGIN{RS="\r\n\r\n"; ORS=""} NR==1{print length($0)+4; exit}' "$TMP_RAW" 2>/dev/null)"
  if [ -z "$HDR_BYTES" ] || [ "$HDR_BYTES" -lt 20 ]; then
    log "Host $host header parse failed"
    return 1
  fi
  $B dd if="$TMP_RAW" of="$TMP_BODY" bs=1 skip="$HDR_BYTES" 2>/dev/null
  SZ="$($B wc -c < "$TMP_BODY" 2>/dev/null || echo 0)"
  if [ "$SZ" -lt 15000 ] || [ "$SZ" -gt 100000 ]; then
    log "Host $host unexpected body size=${SZ}B"
    return 1
  fi
  $B mv -f "$TMP_BODY" "$OUT"
  $B chmod 0644 "$OUT"
  NOW="$(/system/bin/toybox date +%s 2>/dev/null || echo 0)"
  echo "$NOW" > "$STAMP"
  $B rm -f "$TMP_RAW"
  log "Refreshed $OUT OK from $host (${SZ} bytes, epoch=$NOW)"
  return 0
}

for h in xtrapath1.izatcloud.net xtrapath2.izatcloud.net xtrapath3.izatcloud.net; do
  if download_from "$h"; then
    exit 0
  fi
done

log "All XTRA3 hosts failed; keeping existing $OUT"
exit 1
