# OnAir KAAL 1.4

**Everyone needs to update:** the signal is narrower, so 1.4 and 1.3 do not hear each other at 32 kbit/s and above.

Guides and tutorials: https://github.com/adswill/onair-kaal/wiki

## New

- **Your name on the waterfall:** signals 9 kHz and wider spell **KAAL** on anyone's waterfall, or your own text (up to 10 characters), or nothing. It costs about 0.4 dB of range and no bit rate.
- **6 to 7 % narrower** from 32 kbit/s up, with the same bit rates, sound and weak-signal reception. Four services at 128 kbit/s take 141 kHz instead of 151.
- **Up to five services at 72 or 128 kbit/s.**
- **Auto-centre:** the receiver finds a station tuned up to about 40 kHz off and moves onto it.
- **Web stream input:** broadcast an Icecast or SHOUTcast stream, or a sound file on a web server (MP3, Ogg, FLAC; not AAC). On Linux only `http://` addresses.
- **Data stream:** a service can carry your own bytes. Send them to UDP or TCP port 5000 (first service), 5001 and so on; the listener gets them on port 5100, 5101 and so on.
- **A much fuller and simpler API**, with built-in help at `/api/help`. Older scripts still work.
- Now playing shows the artist, and can be read from a text file.
- A log file, `kaal.log`, to send along when reporting a problem.

## Fixed

- The app could crash if the receiver was retuned while it was still searching.
- Stutter and freezes in the first seconds of receiving.
- A station first heard off frequency could stay unreceived even after tuning it in.
- Cancel works while the connection is still being made.

## Packages

| File | System |
|---|---|
| `onair-kaal-1.4-macos-arm64.zip` | macOS 11 or later, Apple silicon |
| `onair-kaal-1.4-linux-x86_64.tar.gz` | Linux, 64-bit Intel/AMD |
| `onair-kaal-1.4-windows-x86_64.zip` | Windows 10 or later, 64-bit |

`SHA256SUMS` has the checksum of each file.

The macOS app is not notarised: the first time, right-click it, choose Open, then Open. On Windows, SmartScreen may ask: choose More info, then Run anyway.

## Licence

GNU GPL v3 or later with the additional attribution term of ADDITIONAL-TERMS.md. The packages include the FFmpeg libraries as an audio-only, LGPL-2.1-or-later build as shared libraries; the exact build recipe is `tools/ffmpeg-audio-only.sh`, and the FFmpeg source is on https://ffmpeg.org/releases/. Credits: THIRD_PARTY.md and the About screen.

The KAVA audio codec library is closed-source and not covered by the GPL (LICENSE-KAVA). It is bundled under the linking permission of KAAL-EXCEPTION.md.

Based on OnAir by Kristijonas Adomaitis - https://on-air.dev
