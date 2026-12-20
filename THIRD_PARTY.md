# Third-party code and credits

From version 2.7 this repository is under the KAAL Source Licence 1.0 (LICENSE), which does not cover the parts listed here: each keeps its own licence and notices. Every third-party piece copied into it, or linked at build time, is listed here.

| Name | Licence | Where | How | Allows use in a closed-source program |
|---|---|---|---|---|
| Dear ImGui (Omar Cornut and contributors) | MIT (`third_party/imgui/LICENSE.txt`, `LICENSES/MIT.txt`) | `third_party/imgui` (core, widgets, GLFW / Metal / OpenGL3 back ends, `onair_wheel.h` is OnAir's own) | vendored, compiled in | yes |
| stb_image, stb_image_write (Sean Barrett) | public domain or MIT (the licence text is at the end of each file) | `third_party/stb` | vendored, compiled in (picture loading for the Transmit page) | yes |
| stb_truetype, stb_rect_pack, stb_textedit (Sean Barrett) | public domain or MIT | `third_party/imgui/imstb_*.h` (ship with ImGui) | vendored | yes |
| RNNoise (Xiph.Org, Mozilla, Jean-Marc Valin) | BSD-3-Clause (`third_party/rnnoise/COPYING`, authors in `AUTHORS`) | `third_party/rnnoise`, two small local edits in `src/denoise.c` (see `README-OnAir.md`) | vendored, compiled in | yes |
| miniaudio (David Reid) | public domain or MIT-0 (notice inside `miniaudio.h`) | `third_party/miniaudio/miniaudio.h`, Linux and Windows sound only | vendored | yes |
| Inter (The Inter Project Authors) | SIL OFL 1.1 (`LICENSES/OFL-1.1.txt`) | `third_party/fonts/Inter-*.ttf`, embedded in `app/ui/typo_fonts.inc` | subset, embedded | yes (embedding a font in a program is allowed; copyright line in `third_party/fonts/README.md`) |
| JetBrains Mono (The JetBrains Mono Project Authors) | SIL OFL 1.1 | `third_party/fonts/JetBrainsMono-*.ttf`, embedded in `app/ui/typo_fonts.inc` | subset, embedded | yes |
| GLFW (Marcus Geelnard, Camilla Löwy) | zlib (`LICENSES/Zlib.txt`) | not copied; the release packages ship the GLFW shared library | linked (pkg-config) | yes |
| FFmpeg 9.1: libavformat, libavcodec, libavutil, libswresample (the FFmpeg developers) | LGPL-2.1-or-later (`COPYING.LGPLv2.1`, `LICENSE.md`, `FFMPEG-BUILD.txt` in `licenses/ffmpeg/` of every package) | not copied; the release packages ship an audio-only, LGPL-only build (no GPL, no non-free parts, no video; network for web streams; decoders for WAV/AIFF PCM, MP3, FLAC, Vorbis and Opus only) | linked as shared libraries (pkg-config) | yes, as long as the libraries stay dynamic and replaceable, and the program's licence lets users modify it for their own use and reverse-engineer it to debug such changes (LGPL-2.1 section 6; see the FFmpeg section below) |
| dav1d (VideoLAN and dav1d authors) | BSD-2-Clause (`LICENSES/dav1d.txt`, `licenses/dav1d.txt` in every package) | not copied; the release packages ship the dav1d shared library | linked (pkg-config), AV1 decoding for KAVL | yes |
| Opus library libopus (Xiph.Org, Skype, Octasic, Jean-Marc Valin and others) | BSD-3-Clause (`LICENSES/opus.txt`, `licenses/opus.txt` in every package) | not copied; the release packages ship the libopus shared library | linked (pkg-config), Opus for KAVL | yes |
| curl header files 8.14.1 (Daniel Stenberg and many contributors) | curl licence, MIT-style (`LICENSES/curl.txt`) | not copied; `tools/ffmpeg-audio-only.sh` downloads them to build `tools/curl-shim.c`, which uses the system's own libcurl on macOS and Linux. libcurl itself is not shipped | headers only | yes |
| MinGW-w64 winpthreads and runtime DLLs (MinGW-w64 project) | MIT-style (winpthreads licence, copied into the package when the DLL is bundled) | Windows package only, if a DLL needs it | shipped next to `onair-kaal.exe` | yes |
| Apple system frameworks (Cocoa, Metal, CoreAudio, Accelerate, ...) | system | not copied | linked on macOS | yes (system libraries) |

No part listed here forbids use in a closed-source program, with the FFmpeg condition above. A few files were rewritten so that every line has one author (see [CONTRIBUTORS-NOTE.md](CONTRIBUTORS-NOTE.md)). The GCC runtime libraries that a Windows package may bundle (libgcc, libstdc++) are GPL-3 with the GCC Runtime Library Exception, which allows any program to use them. The KA Link specification and library (`third_party/kalink`, on the branch kaal-link for now) are CC0 and stay CC0; they are not covered by the KAAL Source Licence.

## FFmpeg: source and replacing the libraries

The FFmpeg libraries are LGPL-2.1-or-later and are linked dynamically, so you can use your own build instead:

- **Source:** https://ffmpeg.org/releases/ffmpeg-9.1.tar.xz (SHA-256 `1a4d394ae63d190a526cd052eb4415c156b5c5e2df37efab41a7de0b8fde2433`). The macOS and Windows packages contain it unmodified. In the Linux package one line of its `configure` is changed (`https_protocol_select="http_protocol"`), so that https goes through the system's libcurl; the script makes that change itself.
- **Exact build:** `tools/ffmpeg-audio-only.sh` in this repository downloads that tarball, checks the checksum, configures it (`--enable-shared --disable-gpl --disable-nonfree --disable-autodetect --disable-everything` plus the listed demuxers and decoders) and installs it. The configure line of each package is also in `licenses/ffmpeg/FFMPEG-BUILD.txt`.
- **Relink:** build FFmpeg 9.1 (or another build with the same library major versions) yourself, then replace the library files in the package: `lib/libav*` and `lib/libswresample*` (Linux), `OnAir KAAL.app/Contents/Frameworks/libav*.dylib` and `libswresample*.dylib` (macOS; re-sign the app with `codesign --force --sign - "OnAir KAAL.app"`), `avcodec-*.dll`, `avformat-*.dll`, `avutil-*.dll`, `swresample-*.dll` (Windows). Or build this program yourself against your FFmpeg: `KAAL_FFMPEG_PREFIX=/your/prefix ./build-kaal.sh`.

## KAVA audio codec library

`kava/include/kava.h` and `kava/lib/<platform>/libkava.a`. Copyright (C) 2026 Kristijonas Adomaitis, all rights reserved; distributed in object form as part of KAAL. Licence: [LICENSE-KAVA](LICENSE-KAVA).

## KAVL narrow-band video library

`kavl/` (source of the KAVL signal: frames, LDPC, transmitter, receiver, packet layer; the ATSC 3.0 LDPC codes and constellations are from the author's own tables). Copyright (c) 2026 Kristijonas Adomaitis (adswill), the author's own work, also published at https://github.com/adswill/kavl. Licence: the KAVL Source Licence in [kavl/LICENSE](kavl/LICENSE); see [kavl/NOTICE](kavl/NOTICE). Keep the copyright lines in each file.

## KAAN analog audio mode library

`kaan/include/kaan/kaan.h` with `kaan/lib/<platform>/libkaan.a`, and KAAN stereo: `kaan/include/kaan/stereo.h` with `kaan/lib/<platform>/libkaanstereo.a`. Copyright (C) 2026 Kristijonas Adomaitis, all rights reserved; distributed in object form as part of KAAL. Licence: [LICENSE-KAAN](LICENSE-KAAN).

## Mesa (Windows package only)

The folder `software-graphics` of the Windows package holds Mesa's software OpenGL (MIT licence) and the LLVM libraries it uses (Apache 2.0 with LLVM exceptions), as built by MSYS2. It is used only when the computer's own graphics cannot open the window. Licence texts are in `licenses/`.
