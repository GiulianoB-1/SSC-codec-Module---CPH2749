# Samsung SSC for OnePlus 15 (CPH2749)

A Zygisk module that adds the Samsung Seamless Codec (SSC) for Galaxy Buds to the OnePlus 15. Without it, the Buds fall back to AAC.

## Download

**[Latest release](https://github.com/GiulianoB-1/SSC-codec-Module---CPH2749/releases/latest)**: one zip for both Android versions. It detects the firmware and uses the matching patches.

| Android | Firmware |
|---|---|
| Android 17 | `CPH2749_17.0.1.203(EX01)` |
| Android 16 | `CPH2749_16.0.3.503(EX01)` |

The installer checks the Bluetooth library and refuses any other firmware. Do not bypass this check, because it could crash Bluetooth.

v1.0 is tested on a real phone with Android 17. On Android 16 it has been tested only in an emulator running that firmware's Bluetooth library.

## New in v1.0

- One module for Android 16 and 17
- Control page (WebUI) in KernelSU
- Sample rate and bit depth can be changed in Developer options
- Dynamic bitrate: drops when the link is weak and recovers by itself
- New 48 kHz / 16-bit mode
- Fixed a startup crash and a false self-pause after several reboots. Both affect v0.4 and v0.5, so please update.

## Requirements

- OnePlus 15 (CPH2749) with one of the firmwares above
- Root with Zygisk or Zygisk Next enabled
- Galaxy Buds with SSC support (tested only with Galaxy Buds3 Pro)

## Installation

1. Download the module zip from the latest release, not the "Source code" files.
2. Flash it in your root app.
3. Reboot and connect your Buds.

## Quality modes

| Quality | Bitrate steps (kbps) |
|---|---|
| 44.1 kHz / 16-bit | 192, 128, 88 |
| 48 kHz / 16-bit | 192, 128, 88 |
| 48 kHz / 24-bit (default) | 192, 128, 88 |
| 96 kHz / 24-bit | 584, 291, 152 |

Samsung's codec defines only these combinations. The bitrate is chosen automatically and cannot be set by hand.

Three ways to change the mode:

- **Module page (WebUI):** open it from the module list in KernelSU. Saves the setting and restarts Bluetooth.
- **Action button:** steps through the modes. Also saves the setting and restarts Bluetooth.
- **Developer options:** use "Bluetooth audio sample rate" and "Bluetooth audio bits per sample", and leave the codec on LHDC. Switches without restarting Bluetooth, but lasts only until Bluetooth or the phone restarts.

## Check that it works

Play music and open the module page. It shows SSC and the current bitrate. Or run this in Termux:

```
su -c 'logcat -d -s SSC15 | tail -20'
```

Look for `SSC selected` and `SSC packets queued`.

## Good to know

- Android shows the codec as LHDC. This is normal: the phone's software audio path only accepts LHDC, so the module reports SSC under that name.
- Keep "Disable Bluetooth A2DP hardware offload" off in Developer options. If it is on, non-LHDC devices may play through the phone speaker.
- The module pauses itself if Bluetooth restarts 5 times within 90 seconds. Resume it on the module page or with Action.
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
