#!/system/bin/sh
# Shared by the Action button and the control page.
#   ssc.sh status      prints key=value lines
#   ssc.sh set 0..3    stores the mode, clears a pause and restarts Bluetooth
#   ssc.sh restart     restarts Bluetooth
D="${SSC_DIR:-/data/adb/modules/ssc_oneplus15}"
BUSY="$D/busy"

restart() {
  echo 1 > "$BUSY"
  cmd bluetooth_manager disable >/dev/null 2>&1; sleep 3
  killall com.android.bluetooth 2>/dev/null; sleep 1
  cmd bluetooth_manager enable >/dev/null 2>&1
  rm -f "$BUSY"
}

case "$1" in
  status)
    echo "version=$(sed -n 's/^version=//p' "$D/module.prop")"
    echo "mode=$(cat "$D/mode" 2>/dev/null)"
    echo "firmware=$(cat "$D/firmware" 2>/dev/null)"
    [ -f "$D/paused" ] && echo "paused=1" || echo "paused=0"
    # A leftover from an interrupted restart does not count.
    [ -n "$(find "$BUSY" -mmin -1 2>/dev/null)" ] && echo "busy=1" || echo "busy=0"
    echo "codec=$(dumpsys bluetooth_manager 2>/dev/null | grep 'mCodecConfig:' | grep -v 'mCodecType:1000000' | head -n 1)"
    L=$(logcat -d -s SSC15 2>/dev/null)
    echo "hook=$(echo "$L" | grep -E 'install (ok|failed)|module inactive|library hook failed' | tail -n 1)"
    echo "selected=$(echo "$L" | grep 'SSC selected' | tail -n 1)"
    echo "stream=$(echo "$L" | grep -E 'encoder started|encoder stopped|bitrate [0-9]+ ->' | tail -n 1)"
    ;;
  set)
    case "$2" in 0|1|2|3) ;; *) echo "unknown mode"; exit 1;; esac
    echo "$2" > "$D/mode" || exit 1
    rm -f "$D/paused" "$D/starts"
    restart
    ;;
  restart) restart;;
  *) echo "usage: ssc.sh status | set 0..3 | restart"; exit 1;;
esac
