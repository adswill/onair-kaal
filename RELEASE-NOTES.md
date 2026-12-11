# OnAir KAAL 1.7

1.7, 1.6 and 1.5 hear each other: no need for everyone to update at once.

Guides and tutorials: https://github.com/adswill/onair-kaal/wiki

## New

- **KAAL-FM:** a normal FM stereo station that any FM radio plays, with RDS (name, song, clock), plus two KAAL digital stations in stepped blocks on either side of it, each with its own name, songs and covers. Choose it under Transmit, Signal: one FM station and up to two digital ones. The KAAL app finds KAAL-FM by itself and shows all three as station tabs. It needs a radio that receives at least 300 kHz (any SDR does).
- **KAAL-AM label:** a left-pointing arrow and the words USB EXTENSION written on the waterfall right of the KAAL-AM signal, in solid letters. No radio hears it.

## Fixed

- **KAAL-AM sound stopped after a second** while the receiver still said Locked and Stereo. It now keeps playing, and comes back by itself after a hiccup from the radio.

## Packages

| File | System |
|---|---|
| `onair-kaal-1.7-macos-arm64.zip` | macOS 11 or later, Apple silicon |
| `onair-kaal-1.7-linux-x86_64.tar.gz` | Linux, 64-bit Intel/AMD |
| `onair-kaal-1.7-windows-x86_64.zip` | Windows 10 or later, 64-bit |

`SHA256SUMS` has the checksum of each file.

The macOS app is not notarised: the first time, right-click it, choose Open, then Open. On Windows, SmartScreen may ask: choose More info, then Run anyway.

## Licence

GNU GPL v3 or later with the additional attribution term of ADDITIONAL-TERMS.md. The packages include the FFmpeg libraries as an audio-only, LGPL-2.1-or-later build as shared libraries; the exact build recipe is `tools/ffmpeg-audio-only.sh`, and the FFmpeg source is on https://ffmpeg.org/releases/. Credits: THIRD_PARTY.md and the About screen.

The KAVA audio codec library is closed-source and not covered by the GPL (LICENSE-KAVA). It is bundled under the linking permission of KAAL-EXCEPTION.md.

Based on OnAir by Kristijonas Adomaitis - https://on-air.dev
