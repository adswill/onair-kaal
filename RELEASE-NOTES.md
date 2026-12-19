# OnAir KAAL 2.5

Listeners need 2.5 for the new KAAL-AM sidebands, the KAAN station info and the alerts. Everything else plays as before.

Guides and tutorials: https://github.com/adswill/onair-kaal/wiki

## New

- **KAAL-AM with two digital sidebands, like HD AM.** Next to the AM sound (now to 7.3 kHz), a 32 kbit/s stereo KAAL service rides in two halves, one on each side of the carrier. The receiver puts both halves back together. Turn **Digital sidebands** off to send plain AM only, 15.4 kHz wide.
- **KAAN stereo shows the station name, the song and a picture.** They come inside the same 38 kHz signal: the name and the song within about 12 seconds, a small picture (the song's cover, or else the station's first picture) within about a minute.
- **Alerts.** Send an emergency, traffic or weather warning, or another announcement, from Station > Alert or the remote control. Every listener sees a coloured banner within seconds, until the station ends it. Works on KAAL-M, KAAL-AM, KAAL-FM and KAAN stereo.

## Better

- **KAAN stereo on poor shortwave.** Far away, with echoes and fading, it no longer screeches: the music comes through, and a deep fade goes quiet for a moment instead. This is in the receiver, so it also helps with stations still on 2.4.
- **Less hiss on KAAN stereo**, most of all in quiet parts and pauses between songs.
- **KAAN stereo stays tuned through deep fades.** It used to drop out and search again for a moment.
- **Remote control uploads on Windows.** With no music folder chosen, the caller now hears why instead of a broken connection.

## Packages

| File | System |
|---|---|
| `onair-kaal-2.5-macos-arm64.zip` | macOS 15 or later, Apple silicon |
| `onair-kaal-2.5-linux-x86_64.tar.gz` | Linux, 64-bit Intel/AMD |
| `onair-kaal-2.5-windows-x86_64.zip` | Windows 10 or later, 64-bit |

`SHA256SUMS` has the checksum of each file.

The macOS app is not notarised: the first time, right-click it, choose Open, then Open. On Windows, SmartScreen may ask: choose More info, then Run anyway.

## Licence

GNU GPL v3 or later with the additional attribution term of ADDITIONAL-TERMS.md. The packages include the FFmpeg libraries as an audio-only, LGPL-2.1-or-later build as shared libraries; the exact build recipe is `tools/ffmpeg-audio-only.sh`, and the FFmpeg source is on https://ffmpeg.org/releases/. Credits: THIRD_PARTY.md and the About screen.

The KAVA audio codec library and the KAAN analog mode library are closed-source and not covered by the GPL (LICENSE-KAVA, LICENSE-KAAN). They are bundled under the linking permission of KAAL-EXCEPTION.md.

Based on OnAir by Kristijonas Adomaitis - https://on-air.dev
