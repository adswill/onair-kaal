# OnAir KAAL 2.4

2.4 receives every station of 2.0 to 2.3. Older versions still play most 2.4 stations, but not services that share their bytes, and they do not show the slideshow.

Guides and tutorials: https://github.com/adswill/onair-kaal/wiki

## New

- **A slideshow, like DAB.** Add up to 16 pictures: the logo shows next to the station name, and every other picture is a slide. Listeners see the slides in turn, after the song's cover, each for the time you choose (4 to 60 seconds). Dots under the picture show how many there are, and a click goes to the next one.
- **Broadcast KAAN stereo.** 2.3 could only receive it. Choose **KAAN stereo** under Broadcast > Signal: analog stereo sound to 15 kHz in 38 kHz, with its music on the waterfall.
- **Services share their bytes.** With 2 to 5 music services at 72 kbit/s, the signal is about 14 % narrower with the same sound: 3 services take 49.1 kHz instead of 57.4 kHz. A busy song gets more of the bytes and a quiet one fewer. It is on by default (**Share bytes between services**).
- **One choice for what a service plays:** Songs, Web stream, Live input or Data, instead of three checkboxes. The service page and Settings have clear headings.

## Faster

- The receiver needs almost half the computing it did, with exactly the same result.
- Receiving needs about a quarter less memory, and receivers you are not listening to give their memory back.

## Packages

| File | System |
|---|---|
| `onair-kaal-2.4-macos-arm64.zip` | macOS 15 or later, Apple silicon |
| `onair-kaal-2.4-linux-x86_64.tar.gz` | Linux, 64-bit Intel/AMD |
| `onair-kaal-2.4-windows-x86_64.zip` | Windows 10 or later, 64-bit |

`SHA256SUMS` has the checksum of each file.

The macOS app is not notarised: the first time, right-click it, choose Open, then Open. On Windows, SmartScreen may ask: choose More info, then Run anyway.

## Licence

GNU GPL v3 or later with the additional attribution term of ADDITIONAL-TERMS.md. The packages include the FFmpeg libraries as an audio-only, LGPL-2.1-or-later build as shared libraries; the exact build recipe is `tools/ffmpeg-audio-only.sh`, and the FFmpeg source is on https://ffmpeg.org/releases/. Credits: THIRD_PARTY.md and the About screen.

The KAVA audio codec library and the KAAN analog mode library are closed-source and not covered by the GPL (LICENSE-KAVA, LICENSE-KAAN). They are bundled under the linking permission of KAAL-EXCEPTION.md.

Based on OnAir by Kristijonas Adomaitis - https://on-air.dev
