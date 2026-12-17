# OnAir KAAL 2.3

2.3, 2.2, 2.1 and 2.0 work together: the KAAL-M signal is the same.

Guides and tutorials: https://github.com/adswill/onair-kaal/wiki

## New

- **KAAN stereo, a signal you can see.** Analog stereo sound to 15 kHz in 38 kHz. Its music shows on the waterfall, every beat as one wave across the whole signal, but other radios do not turn it into music. The receiver finds it by itself within a second and goes on playing while you tune around it. This version receives it; it does not broadcast it.
- **Much better sound for plain USB radios.** Bass from 45 Hz, treble to 11.75 kHz, full strength, and far less pumping in SDR++. The new option **Cleanest sound** goes further for listeners who set AGC Attack and AGC Decay in SDR++ to 1.
- **Web streams:** https and AAC streams on Linux, more HLS stations, links to playlists, and streams that change their format midway.

## Fixed

- Stations were not found, or were lost, in fading.
- Sound that broke up now and then: the receiver keeps a small reserve and makes it larger when the connection needs it.
- A station that plays only a web stream no longer needs a song list to start.

## Faster

- Searching, listening and an open window use less of the processor.

## Packages

| File | System |
|---|---|
| `onair-kaal-2.3-macos-arm64.zip` | macOS 15 or later, Apple silicon |
| `onair-kaal-2.3-linux-x86_64.tar.gz` | Linux, 64-bit Intel/AMD |
| `onair-kaal-2.3-windows-x86_64.zip` | Windows 10 or later, 64-bit |

`SHA256SUMS` has the checksum of each file.

The macOS app is not notarised: the first time, right-click it, choose Open, then Open. On Windows, SmartScreen may ask: choose More info, then Run anyway.

## Licence

GNU GPL v3 or later with the additional attribution term of ADDITIONAL-TERMS.md. The packages include the FFmpeg libraries as an audio-only, LGPL-2.1-or-later build as shared libraries; the exact build recipe is `tools/ffmpeg-audio-only.sh`, and the FFmpeg source is on https://ffmpeg.org/releases/. Credits: THIRD_PARTY.md and the About screen.

The KAVA audio codec library and the KAAN analog mode library are closed-source and not covered by the GPL (LICENSE-KAVA, LICENSE-KAAN). They are bundled under the linking permission of KAAL-EXCEPTION.md.

Based on OnAir by Kristijonas Adomaitis - https://on-air.dev
