# OnAir KAAL 2.8

New: KAHY-TV, digital television that keeps a picture on a weak signal, KAAN-Voice, speech that stays clear on bad shortwave, and KAAN-AM stereo, AM that ordinary radios play too. KAAL-FM hides two extra services inside an ordinary FM signal, and the video modes need much less of your processor.

Guides and tutorials: https://github.com/adswill/onair-kaal/wiki

## New

- **KAHY-TV.** Digital television in a 350 kHz channel (a radio running at 512 kS/s or more is enough). Four picture levels travel in one signal and each listener sees the best one the signal allows: a picture from -4 dB, the best picture from about 16 dB. The sound travels with the picture. On the Broadcast tab choose the Video page, pick a video file; on the Listen tab choose the mode KAHY-TV. The video goes on air within a second and is made while it is sent; the loop has no gap. The option "Prepare first (best picture, takes a moment)" makes the whole video first on all cores ("Preparing the video: N %"). The first two minutes are sent. Works on Mac (Apple silicon), Windows and Linux. It needs the programs ffmpeg and SvtAv1EncApp; if they are missing the program says how to install them (Mac: brew install ffmpeg svt-av1; Linux: sudo apt install ffmpeg svt-av1, with ffmpeg 5.1 or newer, for example on Ubuntu 24.04; Windows: MSYS2 pacman -S mingw-w64-ucrt-x86_64-ffmpeg mingw-w64-ucrt-x86_64-svt-av1, or winget install Gyan.FFmpeg plus SvtAv1EncApp on the PATH).
- **KAAN-AM stereo.** AM for short wave and medium wave: ordinary AM radios play clean mono, this app plays stereo. Choose KAAN-AM stereo on the Broadcast tab (Music and radio) and a width of 9, 10, 12, 16 or 20 kHz; the songs of service 1 are sent. On the Listen tab choose the mode KAAN-AM stereo with the same width: it shows Locked, stereo or mono, and the signal strength. The API has the kind and listen mode `kaanam` and the settings `kaanamwidth` and `kaanamlisten`.
- **KAAN-Voice.** Speech in a 2.7 kHz channel, clearer than SSB on bad shortwave. The receiver finds and locks onto the signal by itself and shows Locked, the signal strength and the quality. To send, choose KAAN-Voice on the Broadcast tab (Voice and chat): play a song file (it loops) or use Hold to talk with the microphone. On the Listen tab choose the mode KAAN-Voice. The API has the kind `kaanvoice`, the setting `voicemic` and the listen mode `kaanvoice`. KA Link lists KAAN-Voice and KAHY-TV as modes.
- **KAAL-FM with two hidden services.** Two extra digital services at 16 kbit/s now travel inside the FM signal itself. The sidebands are gone: on a spectrum it looks like ordinary FM, and an ordinary FM radio plays the main service.
- **KAAN-TV profiles.** Six sizes from 30 kHz to 470 kHz wide, with bigger pictures than before in each. The receiver finds the profile by itself.
- **KASI options.** Picture quality (Normal, High, Best), reach (Normal, Far, Very far) and three wider sizes (16k, 32k and 48k). Sending a picture again makes it sharper at the receiver, and the picture shows while it arrives.
- **Modes in groups.** Broadcast and Listen sort the modes into Music and radio, Video, Voice and chat, and Messages, pictures and data.
- **KAVL full screen.** Full screen and Pop out for received video.

## Better

- **KAAN-TV on the move.** The receiver follows a moving antenna far better, and the picture is cleaner on a weak signal.
- **KAVL.** A clearly better picture at the same bit rate in the narrow live profiles, and about half the processor time to receive. A new listener waits up to 4 seconds for the first picture.
- **KAAL-Lite on SimTX** starts within tens of milliseconds after you press Hold to talk.
- **Less processor time and memory** in the receivers of most modes.
- **KA Link** lists every KAAN-TV profile, KAHY-TV, KAAN-Voice and KAAN-AM stereo.
- **KAAL-AM** is on the air about a second after Start; it took up to five.
- **KAAN** needs a tenth of the processor time to send.

## Fixed

- KAAL-Lite and KAVL no longer stutter on SimTX.
- KASI no longer crashes on Windows while it receives the wide sizes.
- The 235 kHz KAAN-TV profile no longer spills outside its channel.
- The last moments of sound in a KAVL file are no longer cut.

## Good to know

- KAAN-TV and KAAL-FM signals changed: use 2.8 on both ends.
- KAHY-TV and KAVL need ffmpeg to send; KAHY-TV also needs SvtAv1EncApp. The program says how to install them when they are missing.

## Packages

| File | System |
|---|---|
| `onair-kaal-2.8-macos-arm64.zip` | macOS 15 or later, Apple silicon |
| `onair-kaal-2.8-linux-x86_64.tar.gz` | Linux, 64-bit Intel/AMD |
| `onair-kaal-2.8-windows-x86_64.zip` | Windows 10 or later, 64-bit |

`SHA256SUMS` has the checksum of each file.

The macOS app is not notarised: the first time, right-click it, choose Open, then Open. On Windows, SmartScreen may ask: choose More info, then Run anyway.

## Licence

KAAL Source Licence 1.0 (LICENSE), from version 2.7: source-available, not open source. Versions up to 2.6 stay under GPL v3 or later. The packages include the FFmpeg libraries as an audio-only, LGPL-2.1-or-later build as shared libraries; the exact build recipe is `tools/ffmpeg-audio-only.sh`, and the FFmpeg source is on https://ffmpeg.org/releases/. Credits: THIRD_PARTY.md and the About screen.

The KAVA audio codec library and the KAAN analog mode library are closed-source and not covered by the KAAL Source Licence (LICENSE-KAVA, LICENSE-KAAN).

Based on OnAir by Kristijonas Adomaitis - https://on-air.dev

# OnAir KAAL 2.7

Everything from 2.6 plays as before. New: five new modes (chat, satellite, push-to-talk voice, Morse, position beacons), KA Link, ham radio support, a new licence.

Guides and tutorials: https://github.com/adswill/onair-kaal/wiki

## New

- **KAMS chat.** Send short messages that still get through far below the noise, at three speeds.
- **KASA.** Satellite pictures and telemetry, with Doppler tracking so a passing satellite stays in tune.
- **KAAL-Lite.** Push-to-talk voice and text in one SSB channel, about half a second from mouth to ear. Speeds: Far and Clear (both "Instant"), or Fading HF with long interleaving for long-distance HF (about 3 s). You can choose the Microphone on the Talk page.
- **KASI.** Pictures over one SSB voice channel. Sharp on a good signal, still readable at 0 dB. Pick a picture and a size (2k, 4k or 8k) in the Broadcast tab; the Listen tab has a KASI mode that shows each picture with its callsign.
- **KA Morse (KACW).** Morse, Ear (two pitches, easy to read by ear) and Machine (four tones, for computers) in one voice channel.
- **KAVL video.** Digital video with sound, up to 1080p30, in a narrow channel (the picture size sets the width: 720p30 is 38 kHz). Broadcast has a Video page: a video file, which goes on air at once and is encoded while it is sent, or your camera live (Mac), with picture size and strength, repeat and station name. Listen has the mode KAVL, which shows the moving picture and plays the sound in step with it; the wider profiles with Opus sound are about half a second to a second behind the camera. Needs ffmpeg with the AV1 and Opus encoders to send.
- **KAPS position beacons.** Send and see where a station is, in a short beacon.
- **KA Link.** OnAir KAAL can now work as a KA Link server, so OnAir can take its signal directly. There is a KA Link page in the app to start and stop it.
- **Ham radio support.** The new Radio tab connects OnAir KAAL to your radio. Send through the sound card into the radio, receive from the radio's sound card, and press **Tune** to set the radio to your frequency.
- **Sample-rate hint.** The app tells you which sample rate a signal needs, so you can set it in one click.
- **Choose the mode yourself.** If automatic detection picks wrong, you can set the mode by hand.
- **Faster builds and tests.** Tests are split into a fast and a slow group, and the build is quicker.

## Changes

- **New licence.** From 2.7 OnAir KAAL is under the KAAL Source Licence 1.0 (source-available). Versions up to 2.6 stay under GPL v3 or later.

## Packages

| File | System |
|---|---|
| `onair-kaal-2.7-macos-arm64.zip` | macOS 15 or later, Apple silicon |
| `onair-kaal-2.7-linux-x86_64.tar.gz` | Linux, 64-bit Intel/AMD |
| `onair-kaal-2.7-windows-x86_64.zip` | Windows 10 or later, 64-bit |

`SHA256SUMS` has the checksum of each file.

The macOS app is not notarised: the first time, right-click it, choose Open, then Open. On Windows, SmartScreen may ask: choose More info, then Run anyway.

## Licence

KAAL Source Licence 1.0 (LICENSE), from version 2.7: source-available, not open source. Versions up to 2.6 stay under GPL v3 or later. The packages include the FFmpeg libraries as an audio-only, LGPL-2.1-or-later build as shared libraries; the exact build recipe is `tools/ffmpeg-audio-only.sh`, and the FFmpeg source is on https://ffmpeg.org/releases/. Credits: THIRD_PARTY.md and the About screen.

The KAVA audio codec library and the KAAN analog mode library are closed-source and not covered by the KAAL Source Licence (LICENSE-KAVA, LICENSE-KAAN).

Based on OnAir by Kristijonas Adomaitis - https://on-air.dev
