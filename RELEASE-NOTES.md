# OnAir KAAL 2.2

2.2, 2.1 and 2.0 work together: the signal is the same as in 2.1.

Guides and tutorials: https://github.com/adswill/onair-kaal/wiki

## New

- **The API controls the whole app.** The broadcast, every service, songs, pictures, live inputs, the microphone, Spotify, the receiver and the program's own settings. Guide: https://github.com/adswill/onair-kaal/wiki/Remote-Control-and-API
- **Every command answers with what happened.** Start answers once the signal goes out, or says why it does not. A change is answered with the new values, and a skip with the song that comes next and in how many seconds. Errors have a sentence for people and a code for programs.
- **Listening over the API:** connect, tune, volume, record and skip, and get the received pictures, files and texts.
- Play any song of the list, add a whole folder, and send requests as JSON.
- Scripts made for the API since 1.4 keep working. One difference: an answer now comes when the command is done, so a start can take some seconds (`wait=0` answers at once).

## Fixed

- The station's pictures, and which services use a live input, are kept when the program is closed.
- A web page or script that waited for an answer held up all others.
- Receiver settings changed while it was still connecting were lost.

## Packages

| File | System |
|---|---|
| `onair-kaal-2.2-macos-arm64.zip` | macOS 11 or later, Apple silicon |
| `onair-kaal-2.2-linux-x86_64.tar.gz` | Linux, 64-bit Intel/AMD |
| `onair-kaal-2.2-windows-x86_64.zip` | Windows 10 or later, 64-bit |

`SHA256SUMS` has the checksum of each file.

The macOS app is not notarised: the first time, right-click it, choose Open, then Open. On Windows, SmartScreen may ask: choose More info, then Run anyway.

## Licence

GNU GPL v3 or later with the additional attribution term of ADDITIONAL-TERMS.md. The packages include the FFmpeg libraries as an audio-only, LGPL-2.1-or-later build as shared libraries; the exact build recipe is `tools/ffmpeg-audio-only.sh`, and the FFmpeg source is on https://ffmpeg.org/releases/. Credits: THIRD_PARTY.md and the About screen.

The KAVA audio codec library and the KAAN analog mode library are closed-source and not covered by the GPL (LICENSE-KAVA, LICENSE-KAAN). They are bundled under the linking permission of KAAL-EXCEPTION.md.

Based on OnAir by Kristijonas Adomaitis - https://on-air.dev
