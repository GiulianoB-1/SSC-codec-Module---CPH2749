LIB="${SSC_LIB:-/system/lib64/libbluetooth_jni.so}"
WANT=fd6e516494a95b08f423371691c9cac73815beb6737855f109d4f0c88ca8024c
ui_print "- Checking the Bluetooth library"
HAVE=$(sha256sum "$LIB" 2>/dev/null | cut -d' ' -f1)
[ "$HAVE" = "$WANT" ] || abort "! Different firmware. This build is only for CPH2749_16.0.3.503(EX01)."
# Keep the chosen mode when updating; new installs start at 48 kHz / 24-bit.
M=$(cat "${SSC_OLD:-/data/adb/modules/ssc_oneplus15}/mode" 2>/dev/null)
case "$M" in 0|1|2) ;; *) M=1;; esac
echo $M > "$MODPATH/mode"
rm -rf "$MODPATH/source"  # source and licenses stay in the zip
set_perm_recursive "$MODPATH" 0 0 0755 0644
ui_print "- Library matches. Zygisk must be enabled."
case $M in
  0) ui_print "- Mode: 44.1 kHz / 16-bit";;
  1) ui_print "- Mode: 48 kHz / 24-bit (default)";;
  2) ui_print "- Mode: 96 kHz / 24-bit";;
esac
ui_print "- Reboot to activate."
