# OnAir KAAL 2.1

2.1 and 2.0 work together. Only the new "Strong, rings" signal needs 2.1 to listen: 2.0 cannot play it and is designed to ask for an update.

Guides and tutorials: https://github.com/adswill/onair-kaal/wiki

## New

- **Strong, rings:** a new choice in the Signal menu for one service at 4, 8, 16 or 32 kbit/s. Same width and bit rate as Strong, and it needs about 0.15 dB less signal in plain noise. In slow fading it needs about 0.1 dB more, so Strong stays the default.
- **Less work for the computer:** the new KAVA sound takes about half the processor time to encode and about a third less to decode, with the same sound. Measured on an Apple M2 Pro at 16 kbit/s: 4.7 % of one core to encode (was 10.1 %) and 0.9 % to decode (was 1.5 %). The older KAVA rates are lighter too.

## Fixed

- The KAVA encoder at 72 and 128 kbit/s wrote past the end of its memory, which could crash a station. 2.0 has this fault, so stations that send at 72 or 128 kbit/s should update.
- A smaller memory fault in the decoder of the older KAVA sound.

## Packages

| File | System |
|---|---|
| `onair-kaal-2.1-macos-arm64.zip` | macOS 11 or later, Apple silicon |
| `onair-kaal-2.1-linux-x86_64.tar.gz` | Linux, 64-bit Intel/AMD |
| `onair-kaal-2.1-windows-x86_64.zip` | Windows 10 or later, 64-bit |

`SHA256SUMS` has the checksum of each file.

The macOS app is not notarised: the first time, right-click it, choose Open, then Open. On Windows, SmartScreen may ask: choose More info, then Run anyway.

## Licence

GNU GPL v3 or later with the additional attribution term of ADDITIONAL-TERMS.md. The packages include the FFmpeg libraries as an audio-only, LGPL-2.1-or-later build as shared libraries; the exact build recipe is `tools/ffmpeg-audio-only.sh`, and the FFmpeg source is on https://ffmpeg.org/releases/. Credits: THIRD_PARTY.md and the About screen.

The KAVA audio codec library and the KAAN analog mode library are closed-source and not covered by the GPL (LICENSE-KAVA, LICENSE-KAAN). They are bundled under the linking permission of KAAL-EXCEPTION.md.

Based on OnAir by Kristijonas Adomaitis - https://on-air.dev
