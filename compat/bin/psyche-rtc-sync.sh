#!/system/bin/sh
# Restore accurate wall-clock time completely offline using PM8150 /dev/rtc0 + saved offset
# (seeded from Android persist/time/ats_2), and keep the offset updated after NTP sync.

B=/compat/bin/busybox
OFF_FILE=/compat/etc/rtc_offset_ms

# Ensure /dev/rtc0 exists
if [ ! -e /dev/rtc0 ] && [ -f /sys/class/rtc/rtc0/dev ]; then
    rdev=$($B cat /sys/class/rtc/rtc0/dev 2>/dev/null)
    [ -n "$rdev" ] && $B mknod /dev/rtc0 c "${rdev%:*}" "${rdev#*:}" 2>/dev/null && $B chmod 0666 /dev/rtc0
fi

RTC_SEC=$($B cat /sys/class/rtc/rtc0/since_epoch 2>/dev/null)
if [ -n "$RTC_SEC" ] && [ -f "$OFF_FILE" ]; then
    OFF_MS=$($B cat "$OFF_FILE" 2>/dev/null | $B tr -dc '0-9')
    if [ -n "$OFF_MS" ]; then
        OFF_SEC=$((OFF_MS / 1000))
        REAL_SEC=$((RTC_SEC + OFF_SEC))
        # Only apply if target looks like a valid post-2023 timestamp (>= 1700000000)
        if [ "$REAL_SEC" -ge 1700000000 ]; then
            $B date -u -D %s -s "$REAL_SEC" >/dev/null 2>&1 || true
            echo "[psyche-rtc] restored offline UTC=$(date -u) (rtc=$RTC_SEC off_s=$OFF_SEC)"
        fi
    fi
fi

# Ensure timezone is set even offline
TZ_CUR=$(/system/bin/param get persist.time.timezone 2>/dev/null | $B tr -d '\r\n ')
if [ -z "$TZ_CUR" ]; then
    /system/bin/param set persist.time.timezone Asia/Shanghai >/dev/null 2>&1 || true
fi

# Background 1-shot updater: after NTP/manual time change, persist updated RTC offset
(
    $B sleep 45
    NOW_SEC=$($B date -u +%s 2>/dev/null)
    CUR_RTC=$($B cat /sys/class/rtc/rtc0/since_epoch 2>/dev/null)
    if [ -n "$NOW_SEC" ] && [ -n "$CUR_RTC" ] && [ "$NOW_SEC" -ge 1700000000 ]; then
        NEW_OFF_SEC=$((NOW_SEC - CUR_RTC))
        OLD_MS=$($B cat "$OFF_FILE" 2>/dev/null | $B tr -dc '0-9')
        OLD_SEC=$(( ${OLD_MS:-0} / 1000 ))
        DIFF=$((NEW_OFF_SEC - OLD_SEC))
        [ "$DIFF" -lt 0 ] && DIFF=$((-DIFF))
        if [ "$DIFF" -ge 3 ]; then
            echo "${NEW_OFF_SEC}000" > "$OFF_FILE"
            sync
            echo "[psyche-rtc] updated rtc_offset_ms=${NEW_OFF_SEC}000 (diff=${DIFF}s)"
        fi
    fi
) >/data/local/tmp/psyche-rtc-sync.log 2>&1 &
