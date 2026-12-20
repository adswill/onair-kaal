# OnAir KAAL 2.6

Listeners need 2.6 to watch KAAN-TV. Everything else plays as before.

Guides and tutorials: https://github.com/adswill/onair-kaal/wiki

## New

- **KAAN-TV: our own analog television.** Pick a video (MP4, MOV) on Broadcast > Video and send it with its sound: 20 pictures a second, in colour or black and white, landscape (512 x 288) or portrait (288 x 512), all in 470 kHz. Like analog TV, a weaker signal gives a softer, noisier picture instead of none. Other radios see a flat block of noise.
- **Watch it on the Listen page.** The picture comes up by itself with the station's name and what is playing. **Full screen** (or double-click the picture, Esc to go back) and **Pop out** for a window of its own that you can put anywhere.
- KAAN-TV needs a sample rate above 512 kS/s. On the Listen page, **For KAAN-TV** sets 1.024 MS/s in one click.
- The remote control can choose the video, colour and shape (`tvfile`, `tvcolour`, `tvshape`).

## Packages

| File | System |
|---|---|
| `onair-kaal-2.6-macos-arm64.zip` | macOS 15 or later, Apple silicon |
| `onair-kaal-2.6-linux-x86_64.tar.gz` | Linux, 64-bit Intel/AMD |
| `onair-kaal-2.6-windows-x86_64.zip` | Windows 10 or later, 64-bit |

`SHA256SUMS` has the checksum of each file.

The macOS app is not notarised: the first time, right-click it, choose Open, then Open. On Windows, SmartScreen may ask: choose More info, then Run anyway.

## Licence

KAAL Source Licence 1.0 (LICENSE), from version 2.7: source-available, not open source. Versions up to 2.6 stay under GPL v3 or later. The packages include the FFmpeg libraries as an audio-only, LGPL-2.1-or-later build as shared libraries; the exact build recipe is `tools/ffmpeg-audio-only.sh`, and the FFmpeg source is on https://ffmpeg.org/releases/. Credits: THIRD_PARTY.md and the About screen.

The KAVA audio codec library and the KAAN analog mode library are closed-source and not covered by the KAAL Source Licence (LICENSE-KAVA, LICENSE-KAAN).

Based on OnAir by Kristijonas Adomaitis - https://on-air.dev
