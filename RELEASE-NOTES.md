# OnAir KAAL 1.5

**Everyone needs to update:** 1.5 and older versions do not hear each other.

Guides and tutorials: https://github.com/adswill/onair-kaal/wiki

## New

- **Better sound at every bit rate from 8 kbit/s up**, most clearly at 16. Same bit rates, same range.
- **192 and 256 kbit/s**, for up to four services.
- **Fuller treble:** up to 20 kHz at 128, 192 and 256 kbit/s, and brighter sound at 16 to 72.
- **Rides out interference:** a carrier or another signal on top of yours does much less damage.
- **Narrower:** signals from about 9 kHz up are 0.8 kHz narrower (32 kbit/s: 9.4 kHz instead of 10.2). The two dark stripes on the waterfall are gone.
- **Small covers** beside the songs in Up next.

## Packages

| File | System |
|---|---|
| `onair-kaal-1.5-macos-arm64.zip` | macOS 11 or later, Apple silicon |
| `onair-kaal-1.5-linux-x86_64.tar.gz` | Linux, 64-bit Intel/AMD |
| `onair-kaal-1.5-windows-x86_64.zip` | Windows 10 or later, 64-bit |

`SHA256SUMS` has the checksum of each file.

The macOS app is not notarised: the first time, right-click it, choose Open, then Open. On Windows, SmartScreen may ask: choose More info, then Run anyway.

## Licence

GNU GPL v3 or later with the additional attribution term of ADDITIONAL-TERMS.md. The packages include the FFmpeg libraries as an audio-only, LGPL-2.1-or-later build as shared libraries; the exact build recipe is `tools/ffmpeg-audio-only.sh`, and the FFmpeg source is on https://ffmpeg.org/releases/. Credits: THIRD_PARTY.md and the About screen.

The KAVA audio codec library is closed-source and not covered by the GPL (LICENSE-KAVA). It is bundled under the linking permission of KAAL-EXCEPTION.md.

Based on OnAir by Kristijonas Adomaitis - https://on-air.dev
