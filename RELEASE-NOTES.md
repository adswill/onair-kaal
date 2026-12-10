# OnAir KAAL 1.1

**KAAL 1.1 changes the signal. A 1.0 receiver cannot decode a 1.1 broadcast, and the other way round: update both ends.**

## New

- **You can spot KAAL on a waterfall.** Two dark stripes near the lower edge and a short beat once per superframe.
- **Faster lock-on.**
- **Remote control.** A password-protected web page with full control of the broadcast: names, songs, uploads, pictures, bit rate, start and stop. Settings > Remote control.
- **Edit while on air.** Change station names and add or remove songs without stopping.
- **Mono per station.**
- **The station list shows each station's bit rate and stereo or mono.**
- **Pictures arrive much sooner.**
- **Better drums and punch** from an updated KAVA codec.
- The program tells you when a new version is out.

## Fixed

- Windows: the buttons that choose songs, folders and pictures did nothing.
- Windows: "cannot open a window" on virtual machines and computers without OpenGL.
- Windows: songs with accented file names.
- Linux: the file buttons did nothing (needs zenity or kdialog).
- Live input dropped most of its audio. It now starts with the broadcast, with no separate Start button.
- Very narrow signals did not lock.

## Packages

| File | System |
|---|---|
| `onair-kaal-1.1-macos-arm64.zip` | macOS 11 or later, Apple silicon |
| `onair-kaal-1.1-linux-x86_64.tar.gz` | Linux, 64-bit Intel/AMD |
| `onair-kaal-1.1-windows-x86_64.zip` | Windows 10 or later, 64-bit |

`SHA256SUMS` has the checksum of each file.

The macOS app is not notarised: the first time, right-click it, choose Open, then Open. On Windows, SmartScreen may ask: choose More info, then Run anyway.

## Licence

GNU GPL v3 or later with the additional attribution term of ADDITIONAL-TERMS.md. The packages include the FFmpeg libraries as an audio-only, LGPL-2.1-or-later build as shared libraries; the exact build recipe is `tools/ffmpeg-audio-only.sh`, and the FFmpeg source is on https://ffmpeg.org/releases/. Credits: THIRD_PARTY.md and the About screen.

The KAVA audio codec library is closed-source and not covered by the GPL (LICENSE-KAVA). It is bundled under the linking permission of KAAL-EXCEPTION.md.

Based on OnAir by Kristijonas Adomaitis - https://on-air.dev
