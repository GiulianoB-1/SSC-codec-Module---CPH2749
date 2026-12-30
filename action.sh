D="${SSC_DIR:-/data/adb/modules/ssc_oneplus15}"
M=$(cat "$D/mode" 2>/dev/null)
if [ -f "$D/paused" ]; then
  M=0; echo "The module had paused itself after repeated Bluetooth restarts."
  echo "Resuming in the safe mode."
else
  case "$M" in 0) M=3;; 3) M=1;; 1) M=2;; *) M=0;; esac
fi
case $M in
  0) echo "Mode: 44.1 kHz / 16-bit, 192 kbps (safe mode)";;
  3) echo "Mode: 48 kHz / 16-bit, 192 kbps";;
  1) echo "Mode: 48 kHz / 24-bit, 192 kbps (default)";;
  2) echo "Mode: 96 kHz / 24-bit, 584 kbps (highest quality)";;
esac
echo "Restarting Bluetooth..."
sh "$D/ssc.sh" set $M
echo "Done. Reconnect the earbuds."
