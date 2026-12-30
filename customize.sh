LIB="${SSC_LIB:-/system/lib64/libbluetooth_jni.so}"
ui_print "- Checking the Bluetooth library"
case "$(sha256sum "$LIB" 2>/dev/null | cut -d' ' -f1)" in
  fd6e516494a95b08f423371691c9cac73815beb6737855f109d4f0c88ca8024c) FW="16.0.3.503, Android 16";;
  44f650d4eeffa9151445c4608dc4a52e60b4930de6660cd1c666e83999757117) FW="17.0.1.203, Android 17";;
  6d9251f39d1fc0078d2bcaa6a63cf309404865260ca1f5838ee6a9d2d0d4a86f) FW="17.0.2.301, Android 17";;
  *) # Not a firmware I tested. The module looks for the functions it needs when Bluetooth starts, and stays off if anything differs.
    grep -q oplus_a2dp_codec_config "$LIB" 2>/dev/null || abort "! This phone does not have a OnePlus Bluetooth library. Nothing was changed."
    FW="";;
esac
# Keep the chosen mode when updating; new installs start at 48 kHz / 24-bit.
M=$(cat "${SSC_OLD:-/data/adb/modules/ssc_oneplus15}/mode" 2>/dev/null)
case "$M" in 0|1|2|3) ;; *) M=1;; esac
echo $M > "$MODPATH/mode"
rm -rf "$MODPATH/source"  # source and licenses stay in the zip
set_perm_recursive "$MODPATH" 0 0 0755 0644
if [ -n "$FW" ]; then ui_print "- Matches $FW"
else
  ui_print "- Untested firmware: $(getprop ro.build.display.id)"
  ui_print "  The module checks it at the next start and stays off if it does not fit."
  ui_print "  Look at the module page after the reboot."
fi
ui_print "- Zygisk (or Zygisk Next) must be enabled."
case $M in
  0) ui_print "- Mode: 44.1 kHz / 16-bit";;
  1) ui_print "- Mode: 48 kHz / 24-bit (default)";;
  2) ui_print "- Mode: 96 kHz / 24-bit";;
  3) ui_print "- Mode: 48 kHz / 16-bit";;
esac
ui_print "- Change quality later: module page in KernelSU, Action, or Developer options."
ui_print "- Reboot to activate."
