# OnAir KAAL 2.0

**Everyone needs to update.** 2.0 sends a new, better signal. 1.9 and older cannot play it, and 2.0 cannot play the new signal of 1.9. To reach listeners who have not updated yet, tick **Works with KAAL 1.9 and older** on the Signal tab: the station then goes out with the old signal and the old sound, which every version from 1.5 plays.

Guides and tutorials: https://github.com/adswill/onair-kaal/wiki

## New

- **Christmas services:** set the theme of a service to Christmas, and listeners see lights, snow and warm colours while they listen to it. Each listener can keep it still or turn it off.
- **Far fewer dropouts over long distances:** echoes up to the signal's limit of about 2.5 ms no longer break up the sound. In a test at 16 kbit/s strong with echoes of 2.4 ms and slow fading, lost sound went from 32 % to 0.2 % with a good signal.
- **Fast fading:** the receiver follows a quickly changing signal much better.
- **Narrower and sturdier:** every bit rate takes 3 to 10 % less width and needs a little less signal.
- **Backup sound:** when the signal fades, listeners hear a simpler version of the music instead of silence. For one service at 16 kbit/s strong, medium and weak, and 32 kbit/s strong. The signal gets 15 to 35 % wider and is heard about 7 seconds later.
- **Skip button:** tick **Let listeners skip songs**, and each listener can jump to the next song and back to live. The signal gets wider for it.
- **New KAVA sound at 72 and 128 kbit/s:** clearly better than before. 4, 8, 16 and 32 kbit/s have it since 1.9. 1, 2, 24, 192 and 256 kbit/s, and any service set to mono, keep the old KAVA.

One service: its width and the signal to noise it needs on a clean link (fading needs more):

| Level | 32 kbit/s | 16 kbit/s | 8 kbit/s | 4 kbit/s |
|---|---|---|---|---|
| Extra strong | 8.2 kHz, 17.4 dB | 4.2 kHz, 17.4 dB | 2.1 kHz, 17.4 dB | 1.0 kHz, 17.5 dB |
| Strong | 9.1 kHz, 15.6 dB | 4.6 kHz, 15.5 dB | 2.3 kHz, 15.5 dB | 1.1 kHz, 15.7 dB |
| Medium | 13.6 kHz, 10.6 dB | 6.9 kHz, 10.5 dB | 3.4 kHz, 10.6 dB | 1.6 kHz, 10.6 dB |
| Weak | 17.4 kHz, 7.9 dB | 10.3 kHz, 6.5 dB | 4.4 kHz, 7.8 dB | 2.1 kHz, 7.9 dB |
| Extra weak | - | 19.0 kHz, 1.7 dB | 9.4 kHz, 1.7 dB | 4.4 kHz, 1.7 dB |

## Fixed

- Damaged sound is never played any more: each piece is checked as a whole.
- The small random dropouts of the weak levels, just above the signal they need, are gone.
- "Needs about 7 dB, you have 7 dB" no longer shows when the signal is too weak.

## Packages

| File | System |
|---|---|
| `onair-kaal-2.0-macos-arm64.zip` | macOS 11 or later, Apple silicon |
| `onair-kaal-2.0-linux-x86_64.tar.gz` | Linux, 64-bit Intel/AMD |
| `onair-kaal-2.0-windows-x86_64.zip` | Windows 10 or later, 64-bit |

`SHA256SUMS` has the checksum of each file.

The macOS app is not notarised: the first time, right-click it, choose Open, then Open. On Windows, SmartScreen may ask: choose More info, then Run anyway.

## Licence

GNU GPL v3 or later with the additional attribution term of ADDITIONAL-TERMS.md. The packages include the FFmpeg libraries as an audio-only, LGPL-2.1-or-later build as shared libraries; the exact build recipe is `tools/ffmpeg-audio-only.sh`, and the FFmpeg source is on https://ffmpeg.org/releases/. Credits: THIRD_PARTY.md and the About screen.

The KAVA audio codec library and the KAAN analog mode library are closed-source and not covered by the GPL (LICENSE-KAVA, LICENSE-KAAN). They are bundled under the linking permission of KAAL-EXCEPTION.md.

Based on OnAir by Kristijonas Adomaitis - https://on-air.dev
