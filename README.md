# OnAir KAAL

OnAir KAAL broadcasts audio over software-defined radio. It sends and receives KAAL, an open modulation for music and speech.

- **Audio from 1 to 256 kbit/s.** Choose how strong the signal is: a strong level is narrow, a weak one reaches further. 4, 8 and 16 kbit/s have five levels, 32 has four, the others two.
- **Music in stereo from 4 kbit/s**, in a signal from 1 kHz wide.
- **1 to 8 services in one signal.** Each has its own audio, name, song guide and bit rate.
- **KAVL video up to 1080p30 in a narrow channel.** Digital video with sound, from a file or live from your camera; 720p30 fits in 38 kHz.
- **More than audio.** Album covers, synced lyrics, links with QR codes, a show schedule, pictures and small files.
- **KAVA audio codec.** Audio is coded with KAVA, a closed-source library that comes with the program (see [Licence and credits](#licence-and-credits)).
- **Control it from a script.** The API controls the whole program and answers every command with what happened (see [Control it from a script](#control-it-from-a-script)).
- **More modes.** KAMS chat (short messages far below the noise, three speeds), KASA (satellite pictures and telemetry, with Doppler tracking), KAAL-Lite (push-to-talk voice and text in one SSB channel, about half a second from mouth to ear; Far or Clear "Instant", or Fading HF with long interleaving for long-distance HF, about 3 s; you choose the Microphone), KA Morse (Morse, Ear with two pitches, and Machine), KASI (pictures over one SSB voice channel, sharp on a good signal and still readable at 0 dB) and KAPS position beacons. Pick one in the Broadcast tab; the Listen tab can pick the mode too.
- **Transmit** through a SimTX link: the program makes the IQ signal and sends it to a SimTX server.
- **Receive** through `rtl_tcp`: connect to an RTL-SDR server and the receiver finds the signal and its layout by itself (auto-detecting receiver). The Receive page shows a spectrum and waterfall, every station of the signal, what is playing on each one now, and its song guide.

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

1. Open **Broadcast > Radio** and enter the address of your SimTX server under *Connection to SimTX*. The default, `127.0.0.1:1234`, is a placeholder: use your own.
2. In **Broadcast > Services**, add songs or tick **Live input**.
3. Press **Start broadcasting**.

**Receive**

1. Start `rtl_tcp` for your RTL-SDR (for example `rtl_tcp -a 127.0.0.1`), or use a server on your network.
2. Open the **Listen** tab, enter the server address and the frequency, and press **Connect**.
3. The receiver detects the signal by itself and lists the services.

Audio files that can be sent: WAV, MP3, FLAC, Ogg (Vorbis and Opus). Sending is never blocked by the program; check what you are allowed to transmit where you are.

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

- macOS: `brew install cmake ninja pkg-config ffmpeg glfw`
- Linux: the script prints the packages for Debian/Ubuntu, Fedora and Arch.
- Windows: run `build-kaal.bat`. It installs the tools it needs in MSYS2 (install [MSYS2](https://www.msys2.org) first) and starts the script.

Release packages use their own audio-only, LGPL-only FFmpeg, built by `tools/ffmpeg-audio-only.sh`; the release workflow in `.github/workflows/release.yml` shows the whole sequence.

Self-check without a window or sound: `ONAIR_KAAL_CONFIG_DIR=/tmp/kaal-try build-kaal/onair-kaal --hidden --mute --quit-after 2`. Settings live in `~/Library/Application Support/onair-kaal` (macOS), `~/.config/onair-kaal` (Linux) and `%APPDATA%\onair-kaal` (Windows).

## Licence and credits

KAAL Source Licence 1.0 ([LICENSE](LICENSE)), from version 2.7: source-available, not open source. You may read the code, build it, run it for yourself and send pull requests; you may not redistribute it, copy it into other projects, port it or train models on it. Versions up to 2.6 stay under GPL v3 or later for everyone who has them. Credits and licences of the included libraries (Dear ImGui, RNNoise, miniaudio, stb, GLFW, FFmpeg, fonts): [THIRD_PARTY.md](THIRD_PARTY.md). Contributing: [CONTRIBUTING.md](CONTRIBUTING.md). The KA Link specification and library are CC0.

> Based on OnAir by Kristijonas Adomaitis - https://on-air.dev

The KAVA audio codec library ([kava/](kava/)) and the KAAN libraries ([kaan/](kaan/)) are closed-source and not under the KAAL Source Licence: all rights reserved, they may be distributed as part of KAAL ([LICENSE-KAVA](LICENSE-KAVA), [LICENSE-KAAN](LICENSE-KAAN)).
