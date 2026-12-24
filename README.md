# Samsung SSC for OnePlus 15 (CPH2749)

A Zygisk module that adds the Samsung Seamless Codec (SSC) for Galaxy Buds to the OnePlus 15. Without it, the Buds fall back to AAC.

## Choose your version

| Android | Firmware | Download |
|---|---|---|
| Android 17 | `CPH2749_17.0.1.203(EX01)` | [v0.5](https://github.com/GiulianoB-1/SSC-codec-Module---CPH2749/releases/tag/0.5) |
| Android 16 | `CPH2749_16.0.3.503(EX01)` | [v0.4](https://github.com/GiulianoB-1/SSC-codec-Module---CPH2749/releases/tag/0.4) |

The installer checks the Bluetooth library and refuses any other firmware. Do not bypass this check, because it could crash Bluetooth.

## Requirements

- OnePlus 15 (CPH2749) with one of the firmwares above
- Root with Zygisk or Zygisk Next enabled
- Galaxy Buds with SSC support (tested only with Galaxy Buds3 Pro)

## Installation

1. Download the zip for your Android version from the table above, not the "Source code" files.
2. Flash it in your root app.
3. Reboot and connect your Buds.

After updating from Android 16 to 17, flash v0.5. v0.4 does not work on Android 17.

## Quality modes

Tap the module's Action button to change mode, then reconnect your Buds.

| Mode | Quality | Bitrate |
|---|---|---|
| 0 | 44.1 kHz / 16-bit | 192 kbps |
| 1 | 48 kHz / 24-bit (default) | 192 kbps |
| 2 | 96 kHz / 24-bit | 584 kbps |

## Check that it works

Play music, then run this in Termux:

```
su -c 'logcat -d -s SSC15 | tail -20'
```

Look for `SSC selected` and `SSC packets queued`.

## Good to know

- Android shows the codec as LHDC. This is normal: the phone's software audio path only accepts LHDC, so the module reports SSC under that name.
- Keep "Disable Bluetooth A2DP hardware offload" off in Developer options. If it is on, non-LHDC devices may play through the phone speaker.
- The module pauses itself if Bluetooth restarts 5 times within 90 seconds. Tap Action to resume.
- Expect to need a new module version after a system update.

## Build

Run `source/build.sh` on Linux with clang, lld, llvm, git and a JDK.

## Credits and license

- [CodecInjector](https://github.com/wxxsfxyzm/CodecInjector) by wxxsfxyzm (GPL-3.0)
- [samsung-ssc-encoder](https://github.com/WillyBilly06/samsung-ssc-encoder) by WillyBilly06 (BSD-3-Clause)
- Zygisk API header by topjohnwu (0BSD)
- Developed with help from ChatGPT and Claude

Licensed under GPL-3.0-or-later. See [LICENSE](LICENSE) and [NOTICE.md](NOTICE.md).

Not affiliated with Samsung or OnePlus. Use at your own risk, no warranty.
