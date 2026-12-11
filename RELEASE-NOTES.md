# OnAir KAAL 1.6

1.6 and 1.5 hear each other: no need for everyone to update at once.

Guides and tutorials: https://github.com/adswill/onair-kaal/wiki

## New

- **KAAL-AM:** an AM signal any radio plays (SDR++ in AM, or USB for sound up to 11.75 kHz), that the KAAL app plays in **stereo** and with its own **station text** (name, callsign, now playing, clock). Choose it under Transmit, Signal; the KAAL app finds it by itself.
- **USB:** send the music as a plain upper sideband, 300 Hz to 11.75 kHz, for any receiver.
- **Song information from Spotify:** a station that plays through an audio cable can take its now playing, song clock and cover picture from what this computer plays (Spotify or Music on macOS, any player in the Windows media controls, playerctl on Linux), or from your Spotify account, which also sends what comes next. Transmit, Song information.

## Faster

- **Less CPU while listening:** the error correction costs half as much, a receiver uses about a seventh less of a core.
- **Much less CPU while searching:** the voice and data decoder no longer runs (see below), about a fifth of a core saved.
- **Smoother window:** pictures and views are no longer copied on every block, the rate table builds in milliseconds off the window thread, and a stopped receiver no longer works through its backlog.
- **Live input** follows the sound card's clock drift: no more slow build-up of delay.

## Fixed

- A rare crash when a receiver closes or a new connection replaces it.
- An rtl_tcp radio could misreport its speed right after retuning.

## Removed

- **The voice and data mode** is gone from the app: OnAir KAAL is KAAL music, KAAL-AM and USB.

## Packages

| File | System |
|---|---|
| `onair-kaal-1.6-macos-arm64.zip` | macOS 11 or later, Apple silicon |
| `onair-kaal-1.6-linux-x86_64.tar.gz` | Linux, 64-bit Intel/AMD |
| `onair-kaal-1.6-windows-x86_64.zip` | Windows 10 or later, 64-bit |

`SHA256SUMS` has the checksum of each file.

The macOS app is not notarised: the first time, right-click it, choose Open, then Open. On Windows, SmartScreen may ask: choose More info, then Run anyway.

## Licence

GNU GPL v3 or later with the additional attribution term of ADDITIONAL-TERMS.md. The packages include the FFmpeg libraries as an audio-only, LGPL-2.1-or-later build as shared libraries; the exact build recipe is `tools/ffmpeg-audio-only.sh`, and the FFmpeg source is on https://ffmpeg.org/releases/. Credits: THIRD_PARTY.md and the About screen.

The KAVA audio codec library is closed-source and not covered by the GPL (LICENSE-KAVA). It is bundled under the linking permission of KAAL-EXCEPTION.md.

Based on OnAir by Kristijonas Adomaitis - https://on-air.dev
