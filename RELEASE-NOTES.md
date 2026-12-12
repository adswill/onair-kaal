# OnAir KAAL 1.8

1.8 hears everything 1.7, 1.6 and 1.5 send. Two things need 1.8 on the receiving side: stereo at 128, 192 and 256 kbit/s (the new codec version), and the new KAAL-AM (an older app does not pick it up; any AM radio still plays it).

Guides and tutorials: https://github.com/adswill/onair-kaal/wiki

## New

- **KAAL-AM, rebuilt:** still plain AM that any AM radio plays, but the stereo side band, pilot and text below the carrier are replaced by one small digital block. It carries the programme in clean digital stereo, the station name and song, pictures and the song guide. The signal is 2 kHz narrower and flat, with nothing sticking out. If the block is lost, the app carries on with the AM sound, without a jump.
- **KAAN:** a new analog mode. Sound to 5 kHz, spread over 12 kHz so that other radios hear only noise; the app turns it back into clean sound, with quiet passages much cleaner than USB. Choose it under Broadcast, Signal. The app finds it by itself when listening.
- **Broadcast page in tabs:** Music, Station, Pictures and more, Signal. One job at a time, and each service has its own tab.
- **Better stereo at 128, 192 and 256 kbit/s:** the two stereo channels share their bits, and from 192 kbit/s the sound reaches 20 kHz.
- **Update from inside the app.**
- **AAC:** m4a and aac songs in song lists, folders and uploads; AAC and HLS web streams.

## Fixed

- A KAAL signal right next to the tuned one could take over the lock. It no longer does (one very close, much stronger neighbour can still win).
- The receiver is about 1 dB more sensitive.
- KAAL-AM no longer pumps on bass, and has a Loudness slider.
- KAAL-FM runs much lighter on small computers.
- Web streams no longer go silent on air, and stop downloading when the broadcast stops.
- Many fixes for freezes, memory and stability: the window never waits on song files, the data output never blocks the receiver, settings are saved safely, received pictures have a size limit.

## Packages

| File | System |
|---|---|
| `onair-kaal-1.8-macos-arm64.zip` | macOS 11 or later, Apple silicon |
| `onair-kaal-1.8-linux-x86_64.tar.gz` | Linux, 64-bit Intel/AMD |
| `onair-kaal-1.8-windows-x86_64.zip` | Windows 10 or later, 64-bit |

`SHA256SUMS` has the checksum of each file.

The macOS app is not notarised: the first time, right-click it, choose Open, then Open. On Windows, SmartScreen may ask: choose More info, then Run anyway.

## Licence

GNU GPL v3 or later with the additional attribution term of ADDITIONAL-TERMS.md. The packages include the FFmpeg libraries as an audio-only, LGPL-2.1-or-later build as shared libraries; the exact build recipe is `tools/ffmpeg-audio-only.sh`, and the FFmpeg source is on https://ffmpeg.org/releases/. Credits: THIRD_PARTY.md and the About screen.

The KAVA audio codec library and the KAAN analog mode library are closed-source and not covered by the GPL (LICENSE-KAVA, LICENSE-KAAN). They are bundled under the linking permission of KAAL-EXCEPTION.md.

Based on OnAir by Kristijonas Adomaitis - https://on-air.dev
