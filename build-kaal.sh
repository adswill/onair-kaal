#!/usr/bin/env bash
# SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
# Copyright (C) 2026 Kristijonas Adomaitis
#
# One command: check the tools, build onair-kaal, run its tests, say where the program is, optionally package it.
#   ./build-kaal.sh              build + test
#   ./build-kaal.sh --package    ... and make dist-kaal/ (macOS: OnAir KAAL.app + zip, Linux: tar.gz, Windows: zip) with tools/package.sh
#   ./build-kaal.sh --quick      build only the program and the fast logic tests (ctest -R kaalapp_, 5 min limit each)
#   ./build-kaal.sh --clean      start from an empty build folder
#   ./build-kaal.sh --no-test    skip the tests
# FFmpeg: for a package set KAAL_FFMPEG_PREFIX to the audio-only LGPL build of tools/ffmpeg-audio-only.sh (a plain build may use any FFmpeg).
# Windows: run build-kaal.bat (it installs the tools and starts this script inside MSYS2).
set -u
cd "$(dirname "$0")"
ROOT="$(pwd)"
BUILD="$ROOT/build-kaal"
DIST="$ROOT/dist-kaal"
PACKAGE=0; CLEAN=0; TEST=1; QUICK=0
for a in "$@"; do
  case "$a" in
    --package) PACKAGE=1 ;; --clean) CLEAN=1 ;; --no-test) TEST=0 ;; --quick) QUICK=1 ;;
    -h|--help) sed -n 5,12p "$0"; exit 0 ;;
    *) echo "unknown option: $a (try --help)"; exit 2 ;;
  esac
done

case "$(uname -s)" in
  Darwin) OS=mac ;;
  Linux) OS=linux ;;
  MINGW*|MSYS*|CYGWIN*) OS=win ;;
  *) echo "unsupported system $(uname -s)"; exit 2 ;;
esac

if [ -n "${KAAL_FFMPEG_PREFIX:-}" ]; then
  KAAL_FFMPEG_PREFIX="$(cd "$KAAL_FFMPEG_PREFIX" && pwd)"; export KAAL_FFMPEG_PREFIX
  export PKG_CONFIG_PATH="$KAAL_FFMPEG_PREFIX/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
  export LD_LIBRARY_PATH="$KAAL_FFMPEG_PREFIX/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"      # Linux: tests run from the build folder
  export PATH="$KAAL_FFMPEG_PREFIX/bin:$PATH"                                                # Windows: the DLLs sit in bin
fi
# KAAL_DEPS_PREFIX: dav1d/opus/glfw built for an older macOS (tools/macdeps), found before Homebrew's, so the app and its package run on that macOS
EXTRA_CMAKE=()
if [ -n "${KAAL_DEPS_PREFIX:-}" ]; then
  KAAL_DEPS_PREFIX="$(cd "$KAAL_DEPS_PREFIX" && pwd)"; export KAAL_DEPS_PREFIX
  export PKG_CONFIG_PATH="$KAAL_DEPS_PREFIX/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
  EXTRA_CMAKE+=("-DCMAKE_PREFIX_PATH=$KAAL_DEPS_PREFIX")
  [ "$OS" = mac ] && EXTRA_CMAKE+=("-DCMAKE_OSX_DEPLOYMENT_TARGET=${MACOSX_DEPLOYMENT_TARGET:-15.0}")
fi
[ "$PACKAGE" = 1 ] && [ -z "${KAAL_FFMPEG_PREFIX:-}" ] && { echo "--package needs KAAL_FFMPEG_PREFIX (run tools/ffmpeg-audio-only.sh first): a package never ships the system FFmpeg"; exit 1; }

# ---- 1. check what is installed, and say exactly what to install -------------------------------------------------
MISSING=()
need() { command -v "$1" >/dev/null 2>&1 || MISSING+=("$1"); }
need cmake; need ninja; need pkg-config
if [ "$OS" = win ]; then need g++; else need c++; fi
if command -v pkg-config >/dev/null 2>&1; then
  for p in libavformat libavcodec libavutil libswresample glfw3; do
    pkg-config --exists "$p" 2>/dev/null || MISSING+=("$p")
  done
fi
if [ ${#MISSING[@]} -gt 0 ]; then
  echo "Missing: ${MISSING[*]}"
  echo "Install it with ONE of these commands, then run this script again:"
  case "$OS" in
    mac)
      echo "  xcode-select --install          # the compiler (skip if already installed)"
      echo "  brew install cmake ninja pkg-config ffmpeg glfw dav1d opus   # Homebrew: https://brew.sh (any FFmpeg builds the program, release packages use tools/ffmpeg-audio-only.sh)" ;;
    linux)
      echo "  Debian/Ubuntu: sudo apt install -y build-essential git cmake ninja-build pkg-config libavformat-dev libavcodec-dev libavutil-dev libswresample-dev libglfw3-dev libgl1-mesa-dev libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev libwayland-dev libxkbcommon-dev libasound2-dev"
      echo "  Fedora:        sudo dnf install -y gcc-c++ git cmake ninja-build pkgconf-pkg-config ffmpeg-free-devel glfw-devel mesa-libGL-devel libX11-devel libXrandr-devel libXinerama-devel libXcursor-devel libXi-devel wayland-devel libxkbcommon-devel alsa-lib-devel"
      echo "  Arch:          sudo pacman -S --needed base-devel git cmake ninja pkgconf ffmpeg glfw mesa alsa-lib" ;;
    win)
      echo "  pacman -S --needed --noconfirm git zip mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-cmake mingw-w64-ucrt-x86_64-ninja mingw-w64-ucrt-x86_64-pkgconf mingw-w64-ucrt-x86_64-ffmpeg mingw-w64-ucrt-x86_64-glfw"
      echo "  (build-kaal.bat does this for you)" ;;
  esac
  exit 1
fi

# ---- 2. configure + build ------------------------------------------------------------------------------------------
JOBS="${KAAL_JOBS:-}"; if [ -z "$JOBS" ]; then if [ "$OS" = mac ]; then JOBS=$(sysctl -n hw.ncpu); else JOBS=$(nproc 2>/dev/null || echo 2); fi; fi
[ "$CLEAN" = 1 ] && rm -rf "$BUILD"
mkdir -p "$BUILD"
T0=$(date +%s)
echo "== configure ($OS, $JOBS jobs)"
cmake -S "$ROOT" -B "$BUILD" -G Ninja -DCMAKE_BUILD_TYPE=Release ${EXTRA_CMAKE[@]+"${EXTRA_CMAKE[@]}"} > "$BUILD/configure.log" 2>&1 || { tail -30 "$BUILD/configure.log"; echo "configure failed, full log: $BUILD/configure.log"; exit 1; }
echo "== build"
TARGETS=()
if [ "$QUICK" = 1 ]; then   # the program and every logic test that ctest -R ^kaalapp_ will run (a target that is not built would count as a failed test)
  TNAMES=$(ninja -C "$BUILD" -t targets all 2>/dev/null | sed -n 's/^\(test_kaalapp_[a-z0-9_]*\):.*/\1/p' | sort -u | tr '\n' ' ')
  # shellcheck disable=SC2086
  TARGETS=(--target onair-kaal $TNAMES)
fi
cmake --build "$BUILD" -j "$JOBS" ${TARGETS[@]+"${TARGETS[@]}"} > "$BUILD/build.log" 2>&1 || { grep -nE 'error|undefined|FAILED' "$BUILD/build.log" | head -30; echo "build failed, full log: $BUILD/build.log"; exit 1; }
echo "built in $(( $(date +%s) - T0 )) s"
EXE="$BUILD/onair-kaal"; [ "$OS" = win ] && EXE="$BUILD/onair-kaal.exe"

# ---- 3. tests ----------------------------------------------------------------------------------------------------
if [ "$TEST" = 1 ]; then
  echo "== tests"
  CT=(); [ "$QUICK" = 1 ] && CT=(-R "^kaalapp_" --timeout "${KAAL_TEST_TIMEOUT:-300}")   # a guard against a hung test; a slow machine sets a longer one
  [ -n "${KAAL_TEST_EXCLUDE:-}" ] && CT+=(-E "$KAAL_TEST_EXCLUDE")
  ctest --test-dir "$BUILD" --output-on-failure -j "$JOBS" ${CT[@]+"${CT[@]}"} > "$BUILD/ctest.log" 2>&1; rc=$?
  tail -8 "$BUILD/ctest.log"
  [ "$rc" = 0 ] || { grep -A8 "Failed" "$BUILD/ctest.log" | head -80; echo "tests failed"; exit 1; }
fi

# ---- 4. package ----------------------------------------------------------------------------------------------------
if [ "$PACKAGE" = 1 ]; then
  echo "== package"
  KAAL_BUILD="$BUILD" "$ROOT/tools/package.sh" || exit 1
fi

# ---- 5. how to run -----------------------------------------------------------------------------------------------
echo
echo "Done. The program: $EXE"
echo "Run it:  \"$EXE\""
echo "Quick self-check without a window or sound:  ONAIR_KAAL_CONFIG_DIR=/tmp/kaal-try \"$EXE\" --hidden --mute --quit-after 2"
[ "$PACKAGE" = 0 ] && echo "Make a package:  ./build-kaal.sh --package"
exit 0
