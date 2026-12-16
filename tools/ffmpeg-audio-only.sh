#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
#
# Build the FFmpeg libraries the release packages ship: LGPL only, audio only, shared libraries (so users can relink them), built from the
# official release tarball with a pinned SHA-256. No GPL parts, no non-free parts, no video, and none of the patent-encumbered codecs
# (FFmpeg's own AAC decoder and H.264/HEVC are never built). The network is on for web streams (http and https), HLS
# (.m3u8) included; on macOS and Linux also through the system's own libcurl, found when a stream needs it (tools/curl-shim.c): that is https on
# Linux, and TLS 1.3 on macOS. Input OnAir KAAL can read: WAV/AIFF (PCM, A-law, mu-law), MP3, FLAC, Ogg (Vorbis, Opus), Matroska audio, and the
# containers of AAC (MP4/M4A, MPEG-TS, ADTS). AAC itself is decoded by the system: Apple's AudioToolbox here on macOS (aac_at), Media
# Foundation in the app on Windows, a library the user has installed on Linux (app/kaalapp/aac_linux.cpp).
#   tools/ffmpeg-audio-only.sh [PREFIX]      default PREFIX: <repo>/build-ffmpeg/install   (or $KAAL_FFMPEG_PREFIX)
# Works on macOS, Linux and Windows (MSYS2 UCRT64 shell: pacman -S make diffutils mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-pkgconf).
# Afterwards: KAAL_FFMPEG_PREFIX=PREFIX ./build-kaal.sh   (it puts PREFIX on PKG_CONFIG_PATH and the library path).
set -euo pipefail
FFMPEG_VERSION="${FFMPEG_VERSION:-9.1}"
FFMPEG_URL="https://ffmpeg.org/releases/ffmpeg-${FFMPEG_VERSION}.tar.xz"
# SHA-256 of ffmpeg-9.1.tar.xz as pinned by the Homebrew formula (the tarball itself is the one on ffmpeg.org). If you change the version, change this too.
FFMPEG_SHA256="${FFMPEG_SHA256:-1a4d394ae63d190a526cd052eb4415c156b5c5e2df37efab41a7de0b8fde2433}"
HERE="$(cd "$(dirname "$0")/.." && pwd)"
PREFIX="${1:-${KAAL_FFMPEG_PREFIX:-$HERE/build-ffmpeg/install}}"
WORK="$HERE/build-ffmpeg"
JOBS="${KAAL_JOBS:-$( (sysctl -n hw.ncpu 2>/dev/null || nproc 2>/dev/null || echo 2) )}"
mkdir -p "$WORK" "$PREFIX"
TAR="$WORK/ffmpeg-${FFMPEG_VERSION}.tar.xz"
if [ ! -f "$TAR" ]; then curl -fL --retry 3 -o "$TAR.part" "$FFMPEG_URL" && mv "$TAR.part" "$TAR"; fi
if command -v sha256sum >/dev/null 2>&1; then GOT=$(sha256sum "$TAR" | awk '{print $1}'); else GOT=$(shasum -a 256 "$TAR" | awk '{print $1}'); fi
[ "$GOT" = "$FFMPEG_SHA256" ] || { echo "FFmpeg tarball checksum mismatch: got $GOT, expected $FFMPEG_SHA256"; rm -f "$TAR"; exit 1; }
SRC="$WORK/ffmpeg-${FFMPEG_VERSION}"
rm -rf "$SRC"; tar -xf "$TAR" -C "$WORK"
DEMUX="wav,aiff,mp3,flac,ogg,matroska,hls,mpegts,mov,aac,webvtt"   # webvtt: HLS subtitle renditions (text), so a master playlist that lists one still opens
DEC="pcm_s16le,pcm_s24le,pcm_s32le,pcm_u8,pcm_s8,pcm_f32le,pcm_f64le,pcm_s16be,pcm_s24be,pcm_s32be,pcm_alaw,pcm_mulaw,mp3float,mp3,flac,vorbis,opus"
PARSE="mpegaudio,flac,vorbis,opus,aac,aac_latm"
EXTRA=()
CURL_VERSION="8.14.1"   # only its header files are used
CURL_SHA256="f4619a1e2474c4bbfedc88a7c2191209c8334b48fa1f4e53fd584cc12e9120dd"
PROTO="file,http,tcp,crypto"   # crypto: HLS segments sent with AES-128
# https uses the system's own TLS where this FFmpeg has it (Linux would need a library under a licence this build does not take)
case "$(uname -s)" in
  Darwin) if grep -q -- '--enable-securetransport' "$SRC/configure" || grep -q 'securetransport' "$SRC/configure"; then EXTRA+=(--enable-securetransport); PROTO="$PROTO,https,tls"; fi ;;
  MINGW*|MSYS*) EXTRA+=(--enable-schannel); PROTO="$PROTO,https,tls" ;;
esac
case "$(uname -s)" in
  Darwin) EXTRA+=(--enable-audiotoolbox); DEC="$DEC,aac_at" ;;   # AAC through the system's own decoder
esac
case "$(uname -s)" in
  Darwin) EXTRA+=(--extra-cflags="-mmacosx-version-min=${MACOSX_DEPLOYMENT_TARGET:-11.0}" --extra-ldflags="-mmacosx-version-min=${MACOSX_DEPLOYMENT_TARGET:-11.0}") ;;
esac
CHANGES="unmodified"
case "$(uname -s)" in
  Darwin|Linux)
    CTAR="$WORK/curl-${CURL_VERSION}.tar.xz"
    if [ ! -f "$CTAR" ]; then curl -fL --retry 3 -o "$CTAR.part" "https://curl.se/download/curl-${CURL_VERSION}.tar.xz" && mv "$CTAR.part" "$CTAR"; fi
    if command -v sha256sum >/dev/null 2>&1; then GOT=$(sha256sum "$CTAR" | awk '{print $1}'); else GOT=$(shasum -a 256 "$CTAR" | awk '{print $1}'); fi
    [ "$GOT" = "$CURL_SHA256" ] || { echo "curl tarball checksum mismatch: got $GOT, expected $CURL_SHA256"; rm -f "$CTAR"; exit 1; }
    SHIM="$WORK/curl-shim"; rm -rf "$SHIM"; mkdir -p "$SHIM"
    tar -xf "$CTAR" -C "$SHIM" --strip-components=1 "curl-${CURL_VERSION}/include"
    MIN=(); [ "$(uname -s)" = Darwin ] && MIN=(-mmacosx-version-min="${MACOSX_DEPLOYMENT_TARGET:-11.0}")
    cc -O2 -fPIC ${MIN[@]+"${MIN[@]}"} -I"$SHIM/include" -c "$HERE/tools/curl-shim.c" -o "$SHIM/curl-shim.o"
    ar rcs "$SHIM/libcurl.a" "$SHIM/curl-shim.o"
    DL="-lpthread"; [ "$(uname -s)" = Linux ] && DL="-ldl -lpthread"
    printf 'Name: libcurl\nDescription: the system libcurl, loaded when needed\nVersion: %s\nLibs: "%s/libcurl.a" %s\nCflags: "-I%s/include"\n' "$CURL_VERSION" "$SHIM" "$DL" "$SHIM" > "$SHIM/libcurl.pc"
    export PKG_CONFIG_PATH="$SHIM${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
    EXTRA+=(--enable-libcurl); PROTO="$PROTO,libcurl" ;;
esac
if [ "$(uname -s)" = Linux ]; then   # https with no TLS library in FFmpeg itself: the app asks for libcurl for these addresses, but HLS wants the name to exist
  grep -q '^https_protocol_select="tls_protocol"$' "$SRC/configure" || { echo "FFmpeg's configure has changed: look at https_protocol_select"; exit 1; }
  sed -i 's/^https_protocol_select="tls_protocol"$/https_protocol_select="http_protocol"/' "$SRC/configure"
  PROTO="$PROTO,https"
  CHANGES='one line of configure changed: https_protocol_select="http_protocol" (https goes through libcurl)'
fi
CONFIGURE=(./configure --prefix="$PREFIX" --enable-shared --disable-static --enable-pic
  --disable-gpl --disable-version3 --disable-nonfree --disable-autodetect
  --disable-everything --disable-programs --disable-doc --disable-debug
  --disable-avdevice --disable-avfilter --disable-swscale --disable-asm
  --enable-avformat --enable-avcodec --enable-avutil --enable-swresample
  --enable-protocol="$PROTO" --enable-demuxer="$DEMUX" --enable-decoder="$DEC" --enable-parser="$PARSE"
  ${EXTRA[@]+"${EXTRA[@]}"})
( cd "$SRC" && "${CONFIGURE[@]}" > "$WORK/configure.log" 2>&1 ) || { tail -30 "$WORK/configure.log"; exit 1; }
# Refuse to continue if the configuration is not LGPL-only.
grep -q '^#define CONFIG_GPL 0' "$SRC/config.h" && grep -q '^#define CONFIG_NONFREE 0' "$SRC/config.h" && grep -q '^#define CONFIG_VERSION3 0' "$SRC/config.h" \
  || { echo "FFmpeg was not configured as LGPL-only (see $SRC/config.h)"; exit 1; }
for bad in AAC AAC_FIXED AAC_LATM H264 HEVC; do   # the readers (mov, mpegts, aac) are containers; aac_at is the system's decoder
  if grep -qE "^#define CONFIG_${bad}_DECODER 1" "$SRC/config_components.h"; then echo "unexpected $bad decoder in the configuration"; exit 1; fi
done
( cd "$SRC" && make -j"$JOBS" > "$WORK/make.log" 2>&1 && make install >> "$WORK/make.log" 2>&1 ) || { tail -30 "$WORK/make.log"; exit 1; }
# The licence texts and the build record that travel with the libraries in every package.
D="$PREFIX/share/onair-kaal-ffmpeg"; mkdir -p "$D"
cp "$SRC/COPYING.LGPLv2.1" "$SRC/LICENSE.md" "$D/"
{
  echo "FFmpeg $FFMPEG_VERSION, LGPL-2.1-or-later, $CHANGES, audio only."
  echo "Source: $FFMPEG_URL"
  echo "SHA-256: $FFMPEG_SHA256"
  echo "Configure: ${CONFIGURE[*]}"
  echo "These are shared libraries: you may replace them with your own build of FFmpeg (same major version) that you have the source of."
} > "$D/FFMPEG-BUILD.txt"
echo "FFmpeg $FFMPEG_VERSION (LGPL, audio only) installed in $PREFIX"
