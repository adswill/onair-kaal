# OnAir KAAL

OnAir KAAL sends and receives music, speech, television, pictures and messages over software-defined radio, with its own family of signals. The main one is KAAL-M, a digital signal for music and speech.

**Music and radio**

- **KAAL-M.** Digital audio from 1 to 256 kbit/s in a signal from 1 kHz wide, stereo from 4 kbit/s, with 1 to 8 services in one signal. Each service has its own sound, name, song guide and bit rate. It also carries album covers, synced lyrics, links with QR codes, a show schedule, pictures and small files.
- **KAAL-FM.** Any FM radio plays the main service; this app also plays two digital services hidden inside the same FM signal.
- **KAAL-AM.** Any AM radio plays it; this app adds stereo, text and pictures.
- **KAAN and KAAN stereo.** Analog music for this app.
- **KAAN-AM stereo.** AM for medium wave and shortwave, 9 to 20 kHz wide: ordinary AM radios play it in mono, this app in stereo.

**Video**

- **KAVL.** Digital video with sound up to 1080p30 in a narrow channel, from a file or live from your camera (Mac); 720p30 fits in 38 kHz.
- **KAHY-TV.** Digital television, 350 kHz wide. Four picture levels travel in one signal, so the picture gets simpler on a weak signal instead of stopping.
- **KAAN-TV.** Analog television with sound, in six widths from 30 to 470 kHz.

**Voice and chat**

- **KAAL-Lite.** Push-to-talk voice and text in one SSB channel, about half a second from mouth to ear, or Fading HF for long-distance HF (about 3 s).
- **KAAN-Voice.** Speech in a 2.7 kHz channel that stays clearer than SSB on bad shortwave.
- **KAMS.** Text chat that works far below the noise.
- **KACW.** Morse, Ear (two pitches) and Machine text.

**Messages, pictures and data**

- **KAAL-HF** messages and files over shortwave, **KASI** pictures, **KASA** satellite pictures and telemetry, **KAPS** position beacons.

**Radios and control**

- **Transmit** through a SimTX server, or through your own ham radio's sound card (the **Radio** tab). You can also save the signal to a WAV file.
- **Receive** through `rtl_tcp` or your radio's sound card. The receiver finds the music signals by itself; for the other modes choose the mode on the **Listen** tab.
- **KA Link** gives the received signal to other programs, such as OnAir.
- **Control it from a script** with the [API](#control-it-from-a-script).

**Documentation, tutorials and guides: [the wiki](https://github.com/adswill/onair-kaal/wiki).**

## Download

Get the package for your computer from the Releases page of this repository: `onair-kaal-<version>-macos-arm64.zip`, `onair-kaal-<version>-linux-x86_64.tar.gz` or `onair-kaal-<version>-windows-x86_64.zip`. `SHA256SUMS` lets you check the download.

| System | Start it |
|---|---|
| macOS (Apple silicon) | Unzip, drag `OnAir KAAL.app` to Applications. The app is not notarised: the first time, right-click it, choose **Open**, then **Open** again. If macOS offers no Open button: try once, then System Settings > Privacy & Security > **Open Anyway**. |
| Linux (x86_64) | `tar xzf onair-kaal-*-linux-x86_64.tar.gz`, then run `onair-kaal-*/onair-kaal`. All libraries are inside the folder. |
| Windows (x86_64) | Unzip and run `onair-kaal.exe`. If SmartScreen warns, choose **More info**, then **Run anyway**. |

## Quick start

**Transmit**

1. Open **Broadcast** and its **Signal** tab. Choose the kind of signal, and enter the address of your SimTX server under *Connection to SimTX*.
2. On the **Music** tab, add songs or choose **Live input**. Video, voice and message modes have their own page there instead.
3. Press **Start broadcasting**.

**Receive**

1. Start `rtl_tcp` for your RTL-SDR (for example `rtl_tcp -a 127.0.0.1`), or use a server on your network.
2. Open the **Listen** tab, enter the server address and the frequency, and press **Connect**.
3. The receiver detects music signals by itself and lists the services. For another kind of signal, choose it under **Mode**.

Audio files that can be sent: WAV, MP3, FLAC, Ogg (Vorbis and Opus). Sending video needs ffmpeg on your computer, and KAHY-TV also needs SvtAv1EncApp; the program says how to install them. Sending is never blocked by the program; check what you are allowed to transmit where you are.

## Control it from a script

Turn on **Settings > Remote control from a web browser**, then any script, program or browser can control the broadcast, the songs, the pictures, the receiver and every setting over HTTP. Answers are JSON:

```bash
curl "http://localhost:8073/api/start?key=PASSWORD"
```

```json
{"ok": true, "done": "On air", "state": "on"}
```

**API guide: [docs/API.md](docs/API.md)**, with a quick start, every command and setting, and examples. The same guide is [in the wiki](https://github.com/adswill/onair-kaal/wiki/Remote-Control-and-API).

## Build from source

```
./build-kaal.sh
```

The script checks the tools, says what to install if something is missing, builds the program and runs the tests. Options: `--quick` (program and fast tests only), `--package` (make the release package, needs the audio-only FFmpeg below), `--clean`, `--no-test`. `KAAL_JOBS=2` limits the build jobs. The program is `build-kaal/onair-kaal` (`onair-kaal --version` shows the version and notices).

- macOS: `brew install cmake ninja pkg-config ffmpeg glfw dav1d opus`
- Linux: the script prints the packages for Debian/Ubuntu, Fedora and Arch.
- Windows: run `build-kaal.bat`. It installs the tools it needs in MSYS2 (install [MSYS2](https://www.msys2.org) first) and starts the script.

Release packages use their own audio-only, LGPL-only FFmpeg, built by `tools/ffmpeg-audio-only.sh`; the release workflow in `.github/workflows/release.yml` shows the whole sequence.

Self-check without a window or sound: `ONAIR_KAAL_CONFIG_DIR=/tmp/kaal-try build-kaal/onair-kaal --hidden --mute --quit-after 2`. Settings live in `~/Library/Application Support/onair-kaal` (macOS), `~/.config/onair-kaal` (Linux) and `%APPDATA%\onair-kaal` (Windows).

## Licence and credits

KAAL Source Licence 1.0 ([LICENSE](LICENSE)), from version 2.7: source-available, not open source. You may read the code, build it, run it for yourself and send pull requests; you may not redistribute it, copy it into other projects, port it or train models on it. Versions up to 2.6 stay under GPL v3 or later for everyone who has them. Credits and licences of the included libraries (Dear ImGui, RNNoise, miniaudio, stb, GLFW, FFmpeg, dav1d, Opus, fonts): [THIRD_PARTY.md](THIRD_PARTY.md). Contributing: [CONTRIBUTING.md](CONTRIBUTING.md). The KA Link specification and library are CC0.

> Based on OnAir by Kristijonas Adomaitis - https://on-air.dev

The KAVA audio codec library ([kava/](kava/)) and the KAAN libraries ([kaan/](kaan/)) are closed-source and not under the KAAL Source Licence: all rights reserved, they may be distributed as part of KAAL ([LICENSE-KAVA](LICENSE-KAVA), [LICENSE-KAAN](LICENSE-KAAN)).
