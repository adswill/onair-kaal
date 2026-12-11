# OnAir KAAL 1.3

1.3 and 1.2 hear each other. The one exception: **several services at 72 or 128 kbit/s** need 1.3 at both ends.

Guides and tutorials: https://github.com/adswill/onair-kaal/wiki

## New

- **Up to four services at 72 or 128 kbit/s**, also mixed with slower ones, such as one at 72 and the rest at 32. A button picks a wider signal when your rates do not fit.
- **Reconnects by itself** if the connection to SimTX drops, and carries on where it stopped.
- **Import a song list** from a text file (one song file per line).
- **A simpler layout:** no more tabs inside tabs. Listen and Broadcast show everything side by side.
- Listening: the bit rate and stereo/mono are shown beside each service, and the station logo has its own place, apart from the song picture.
- A new app icon on macOS.

## Fixed

- Windows: the app could stop responding when adding a picture.
- The list of upcoming songs had disappeared from the Listen page.

## Packages

| File | System |
|---|---|
| `onair-kaal-1.3-macos-arm64.zip` | macOS 11 or later, Apple silicon |
| `onair-kaal-1.3-linux-x86_64.tar.gz` | Linux, 64-bit Intel/AMD |
| `onair-kaal-1.3-windows-x86_64.zip` | Windows 10 or later, 64-bit |

`SHA256SUMS` has the checksum of each file.

The macOS app is not notarised: the first time, right-click it, choose Open, then Open. On Windows, SmartScreen may ask: choose More info, then Run anyway.

## Licence

GNU GPL v3 or later with the additional attribution term of ADDITIONAL-TERMS.md. The packages include the FFmpeg libraries as an audio-only, LGPL-2.1-or-later build as shared libraries; the exact build recipe is `tools/ffmpeg-audio-only.sh`, and the FFmpeg source is on https://ffmpeg.org/releases/. Credits: THIRD_PARTY.md and the About screen.

The KAVA audio codec library is closed-source and not covered by the GPL (LICENSE-KAVA). It is bundled under the linking permission of KAAL-EXCEPTION.md.

Based on OnAir by Kristijonas Adomaitis - https://on-air.dev
