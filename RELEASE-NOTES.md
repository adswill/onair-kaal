# OnAir KAAL 1.9

1.9 hears everything 1.8, 1.7, 1.6 and 1.5 send. To hear the new sound or the new signal, listeners need 1.9 too. If yours are still on 1.8, tick **Works with KAAL 1.8 and older** on the Signal tab: the station then goes out as before, with the old sound.

**Updating from 1.8?** That box stays ticked for your station, so nothing changes for your listeners. Untick it to send the new sound and the new signal.

Guides and tutorials: https://github.com/adswill/onair-kaal/wiki

## New

- **New KAVA sound at 4, 8, 16 and 32 kbit/s:** much better music, in full stereo at all four. It is heard about 2 seconds later than the old sound.
- **24, 72 kbit/s and above keep the old KAVA**, and so does any service set to mono. The bit rate list says *new KAVA* or *old KAVA* on every line.
- **New signal:** it gets through better, and you choose how well it must cope with weak reception:

| Level | 32 kbit/s | 16 kbit/s | 8 kbit/s | 4 kbit/s |
|---|---|---|---|---|
| Extra strong | 8.4 kHz, 17.5 dB | 4.3 kHz, 17.5 dB | 2.1 kHz, 17.5 dB | 1.0 kHz, 17.6 dB |
| Strong | 9.4 kHz, 15.7 dB | 4.8 kHz, 15.6 dB | 2.4 kHz, 15.6 dB | 1.1 kHz, 15.8 dB |
| Medium | 14.0 kHz, 10.7 dB | 7.1 kHz, 10.7 dB | 3.5 kHz, 10.7 dB | 1.7 kHz, 10.7 dB |
| Weak | 18.0 kHz, 8.0 dB | 10.7 kHz, 6.7 dB | 4.5 kHz, 7.9 dB | 2.2 kHz, 8.0 dB |
| Extra weak | - | 19.6 kHz, 1.8 dB | 9.7 kHz, 1.8 dB | 4.6 kHz, 1.8 dB |

  One service: the width, and the signal to noise it needs on a clean link. Fading needs more. The receiver finds the level by itself. Other bit rates have strong and weak.
- **KAAL-HF:** messages and files over short wave, in one voice channel (2.7 kHz). Four speeds; the slowest gets through at -11 dB. Listeners can tune in at any moment.
- **A text about each service**, beside the one about the station, up to 500 characters each.
- **Now-playing text and file for each service.**
- **Faster tune-in:** the sound starts sooner, and the station name shows almost at once.
- **The sender's version** is shown while listening, and the app says so when a station needs a newer version.

## Fixed

- Of two stations side by side, the receiver takes the one you tuned to.
- **Next song** and **Previous song**: the chosen song shows at once, every click counts, and *On air* shows the song that is really being sent.
- **Shuffle** no longer plays the same song twice in a row.
- The receiver copes better with static crashes and unsteady radios.
- The sender's peaks are lower, so an amplifier can send the same signal with more power.

## Packages

| File | System |
|---|---|
| `onair-kaal-1.9-macos-arm64.zip` | macOS 11 or later, Apple silicon |
| `onair-kaal-1.9-linux-x86_64.tar.gz` | Linux, 64-bit Intel/AMD |
| `onair-kaal-1.9-windows-x86_64.zip` | Windows 10 or later, 64-bit |

`SHA256SUMS` has the checksum of each file.

The macOS app is not notarised: the first time, right-click it, choose Open, then Open. On Windows, SmartScreen may ask: choose More info, then Run anyway.

## Licence

GNU GPL v3 or later with the additional attribution term of ADDITIONAL-TERMS.md. The packages include the FFmpeg libraries as an audio-only, LGPL-2.1-or-later build as shared libraries; the exact build recipe is `tools/ffmpeg-audio-only.sh`, and the FFmpeg source is on https://ffmpeg.org/releases/. Credits: THIRD_PARTY.md and the About screen.

The KAVA audio codec library and the KAAN analog mode library are closed-source and not covered by the GPL (LICENSE-KAVA, LICENSE-KAAN). They are bundled under the linking permission of KAAL-EXCEPTION.md.

Based on OnAir by Kristijonas Adomaitis - https://on-air.dev
