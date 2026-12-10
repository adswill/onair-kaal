# OnAir KAAL 1.0

The first release of OnAir KAAL for macOS (Apple silicon), Linux (x86_64) and Windows (x86_64).

## What it does

- **Stations from 1 to 72 kbit/s.** Every bit rate comes in a strong variant (more audio quality, needs a good signal) and a weak variant (less audio, reaches further).
- **1 to 8 stations in one signal.** Each station has its own audio, name and song guide.
- **Receive page.** It lists every station in the signal, plays the one you pick, shows what each station is playing now, and keeps the song guide of every station.
- **Auto-detecting receiver.** Connect to an `rtl_tcp` server and tune. The receiver finds the signal and works out its layout; you do not choose a profile.
- **Transmit through a SimTX link.** Transmit is never blocked: the program does not refuse a frequency or a band. You decide what you are allowed to send.
- **KAVA audio codec.** The audio of every station is coded with KAVA.
- **Link-rate match.** The rate of the signal matches the rate of the SimTX link.
- **Audio formats.** WAV, MP3, FLAC, Ogg Vorbis and Ogg Opus files can be sent.

## Packages

| File | System |
|---|---|
| `onair-kaal-1.0-macos-arm64.zip` | macOS 11 or later, Apple silicon |
| `onair-kaal-1.0-linux-x86_64.tar.gz` | Linux, 64-bit Intel/AMD |
| `onair-kaal-1.0-windows-x86_64.zip` | Windows 10 or later, 64-bit |

`SHA256SUMS` has the checksum of each file.

The macOS app is not notarised: the first time, right-click it, choose Open, then Open. On Windows, SmartScreen may ask: choose More info, then Run anyway.

## Licence

GNU GPL v3 or later with the additional attribution term of ADDITIONAL-TERMS.md. The packages include the FFmpeg libraries as an audio-only, LGPL-2.1-or-later build as shared libraries; the exact build recipe is `tools/ffmpeg-audio-only.sh`, and the FFmpeg source is on https://ffmpeg.org/releases/. Credits: THIRD_PARTY.md and the About screen.

The KAVA audio codec library is closed-source and not covered by the GPL (LICENSE-KAVA). It is bundled under the linking permission of KAAL-EXCEPTION.md.

Based on OnAir by Kristijonas Adomaitis - https://on-air.dev
