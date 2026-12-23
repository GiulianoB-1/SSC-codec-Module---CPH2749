D="${SSC_DIR:-/data/adb/modules/ssc_oneplus15}"
M=$(cat "$D/mode" 2>/dev/null)
if [ -f "$D/paused" ]; then
  M=0; echo "The module had paused itself after repeated Bluetooth restarts."
  echo "Resuming in the safe mode."
else
  case "$M" in 0) M=1;; 1) M=2;; *) M=0;; esac
fi
echo $M > "$D/mode"; rm -f "$D/paused" "$D/starts"
case $M in
  0) echo "Mode: 44.1 kHz / 16-bit, 192 kbps (safe mode)";;
  1) echo "Mode: 48 kHz / 24-bit, 192 kbps (default)";;
  2) echo "Mode: 96 kHz / 24-bit, 584 kbps (highest quality)";;
esac
echo "Restarting Bluetooth..."
cmd bluetooth_manager disable >/dev/null 2>&1; sleep 3
killall com.android.bluetooth 2>/dev/null; sleep 1
cmd bluetooth_manager enable >/dev/null 2>&1
echo "Done. Reconnect the earbuds."
