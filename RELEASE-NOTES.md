# OnAir KAAL 1.2

**KAAL 1.2 changes the signal. A 1.1 receiver cannot decode a 1.2 broadcast, and the other way round: update both ends.**

Guides and tutorials: https://github.com/adswill/onair-kaal/wiki

## New

- **A new layout**, built around two jobs: Listen and Broadcast.
- **Album covers** from your song files, and **synced lyrics** from `.lrc` files.
- **Station information:** station name, about text with clickable links, QR codes, show schedule, weather and transmitter location with distance and direction.
- **Pictures** for the station and for each service.
- **Send a small file** (up to 48 KB), such as the programme as a PDF.
- **A different bit rate for each service**, sharing the same channel.
- **Better sound at 16, 24 and 32 kbit/s.**
- **128 kbit/s**, and better sound at 72 kbit/s.
- **Narrower signal:** about 6 % less width for the same quality.
- **Broadcast sound** (evens out the volume) and **talk over the music** with a microphone.
- **Live input on every service.**
- **Now-playing API** so your own scripts can say what is on.
- Receiver: sample rate setting, spectrum zoom and constellation view.

## Fixed

- Click to tune ran away while the mouse button was held.
- Receiving uses less processor.

## Packages

| File | System |
|---|---|
| `onair-kaal-1.2-macos-arm64.zip` | macOS 11 or later, Apple silicon |
| `onair-kaal-1.2-linux-x86_64.tar.gz` | Linux, 64-bit Intel/AMD |
| `onair-kaal-1.2-windows-x86_64.zip` | Windows 10 or later, 64-bit |

`SHA256SUMS` has the checksum of each file.

The macOS app is not notarised: the first time, right-click it, choose Open, then Open. On Windows, SmartScreen may ask: choose More info, then Run anyway.

## Licence

GNU GPL v3 or later with the additional attribution term of ADDITIONAL-TERMS.md. The packages include the FFmpeg libraries as an audio-only, LGPL-2.1-or-later build as shared libraries; the exact build recipe is `tools/ffmpeg-audio-only.sh`, and the FFmpeg source is on https://ffmpeg.org/releases/. Credits: THIRD_PARTY.md and the About screen.

The KAVA audio codec library is closed-source and not covered by the GPL (LICENSE-KAVA). It is bundled under the linking permission of KAAL-EXCEPTION.md.

Based on OnAir by Kristijonas Adomaitis - https://on-air.dev
