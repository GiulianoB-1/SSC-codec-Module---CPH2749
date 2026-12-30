# Samsung SSC for OnePlus 15

A Zygisk module that adds the Samsung Seamless Codec (SSC) for Galaxy Buds to the OnePlus 15. Without it, the Buds fall back to AAC.

## Download

**[Latest release](https://github.com/GiulianoB-1/SSC-codec-Module---CPH2749/releases/latest)**: one zip for every supported firmware. It detects the firmware by itself.

| Firmware | Android | Status |
|---|---|---|
| 17.0.2.301 | 17 | Works on a CPH2745 |
| 17.0.1.203 | 17 | Works on a CPH2749 |
| 16.0.3.503 | 16 | Checked against the library of a CPH2749. Not confirmed on a phone since v1.0 |

**Other OnePlus 15 firmware:** you can install the module and try it. It looks for the functions it needs by name and compares their code with firmware that is known to work. If anything differs, it stays off and Bluetooth works as usual, without SSC. The module page shows the result after a reboot. This check has been tested in an emulator, but not yet on a phone with an unknown firmware.

If the page says that your firmware is not supported, run [`ssc_report.sh`](https://github.com/GiulianoB-1/SSC-codec-Module---CPH2749/releases/latest) as root and send the resulting file by private message on XDA.

## New in v1.2

- Checks unknown firmware by itself, so small system updates should no longer need a new version
- The module page shows whether your firmware is supported

## New in v1.1

- Support for firmware 17.0.2.301

## New in v1.0

- One module for Android 16 and 17
- Control page (WebUI) in KernelSU
- Sample rate and bit depth can be changed in Developer options
- Dynamic bitrate: drops when the link is weak and recovers by itself
- New 48 kHz / 16-bit mode
- Fixed a startup crash and a false self-pause after several reboots. Both affect v0.4 and v0.5, so please update.

## Requirements

- OnePlus 15 on Android 16 or 17
- Root with Zygisk or Zygisk Next enabled
- Galaxy Buds with SSC support (works with Galaxy Buds3 Pro and Galaxy Buds2 Pro)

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
- After a system update, the module checks the new firmware by itself. A large update may still need a new module version.

## Build

Run `source/build.sh` on Linux with clang, lld, llvm, git and a JDK.

## Credits and license

- [CodecInjector](https://github.com/wxxsfxyzm/CodecInjector) by wxxsfxyzm (GPL-3.0)
- [samsung-ssc-encoder](https://github.com/WillyBilly06/samsung-ssc-encoder) by WillyBilly06 (BSD-3-Clause)
- Zygisk API header by topjohnwu (0BSD)


Licensed under GPL-3.0-or-later. See [LICENSE](LICENSE) and [NOTICE.md](NOTICE.md).

Not affiliated with Samsung or OnePlus. Use at your own risk, no warranty.
