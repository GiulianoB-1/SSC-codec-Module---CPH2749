# Samsung SSC for OnePlus 15 (CPH2749)

A Zygisk module adding Samsung Seamless Codec (SSC) support for Galaxy Buds on the OnePlus 15.

## Compatibility

- Firmware: `CPH2749_16.0.3.503(EX01)` only.
- Root with Zygisk enabled.
- The installer checks the SHA-256 of `libbluetooth_jni.so` and rejects incompatible firmware.

## Installation

1. Obtain the flashable module ZIP (upload pending).
2. Install it through your compatible root module manager.
3. Reboot with Zygisk enabled.
4. Connect your compatible Galaxy Buds.

Use the module's Action button to change quality:

| Mode | Quality |
|---|---|
| 0 | 44.1 kHz / 16-bit |
| 1 | 48 kHz / 24-bit (default) |
| 2 | 96 kHz / 24-bit |

## Version

0.3 (version code 3). Do not assume compatibility with other firmware versions. Disable or uninstall the module if Bluetooth becomes unstable.

## Source and credits

Developed by Giuliano with ChatGPT and Claude, based on [CodecInjector](https://github.com/wxxsfxyzm/CodecInjector) and [samsung-ssc-encoder](https://github.com/WillyBilly06/samsung-ssc-encoder). Zygisk API header by topjohnwu.

The supplied module declares GPL-3.0-or-later licensing, with third-party components under their respective licenses. Full source and notices are included in the supplied ZIP; repository upload is pending.

Not affiliated with Samsung or OnePlus. No warranty.
