#!/usr/bin/env bash
# SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
# Copyright (C) 2026 Kristijonas Adomaitis
#
# Make the release package of this platform in dist-kaal/ from an existing build (build-kaal/). Needs the audio-only LGPL FFmpeg from
# tools/ffmpeg-audio-only.sh (KAAL_FFMPEG_PREFIX): a package is never made with a system FFmpeg, which may carry GPL or patented codecs.
#   macOS   onair-kaal-<version>-macos-<arch>.zip      OnAir KAAL.app (libs in Contents/Frameworks, ad-hoc signed) + READ ME FIRST.txt + licences
#   Linux   onair-kaal-<version>-linux-<arch>.tar.gz   program + lib/ ($ORIGIN rpath) + licences
#   Windows onair-kaal-<version>-windows-<arch>.zip    onair-kaal.exe + DLLs next to it + licences
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${KAAL_BUILD:-$HERE/build-kaal}"; DIST="$HERE/dist-kaal"
FF="${KAAL_FFMPEG_PREFIX:-}"
[ -n "$FF" ] && [ -d "$FF/lib" ] || { echo "KAAL_FFMPEG_PREFIX is not set: run tools/ffmpeg-audio-only.sh and build with it first"; exit 1; }
FF="$(cd "$FF" && pwd)"
DEPS="${KAAL_DEPS_PREFIX:-/nonexistent-deps}"; [ -d "$DEPS" ] && DEPS="$(cd "$DEPS" && pwd)"   # dav1d/opus/glfw built for an older macOS (see build-kaal.sh)
VER=$(sed -n 's/.*project(onair-kaal VERSION \([0-9.]*\).*/\1/p' "$HERE/CMakeLists.txt" | head -1)
case "$(uname -s)" in Darwin) OS=macos ;; Linux) OS=linux ;; MINGW*|MSYS*|CYGWIN*) OS=windows ;; *) echo "unsupported system"; exit 2 ;; esac
ARCH=$(uname -m); [ "$ARCH" = aarch64 ] && ARCH=arm64; [ "$OS" = linux ] && [ "$ARCH" = arm64 ] && ARCH=aarch64; [ "$OS" = windows ] && ARCH=x86_64
EXE="$BUILD/onair-kaal"; [ "$OS" = windows ] && EXE="$BUILD/onair-kaal.exe"
if [ "$OS" = windows ]; then export PATH="$FF/bin:$PATH"; fi   # ldd looks the DLLs up on PATH
[ -f "$EXE" ] || { echo "no program at $EXE: build first (./build-kaal.sh)"; exit 1; }
NAME="onair-kaal-$VER-$OS-$ARCH"
rm -rf "$DIST"; mkdir -p "$DIST"

# the shared libraries FILE needs that are not part of the system: our FFmpeg, GLFW, and on Windows the MSYS2 runtime DLLs
libs_of() {
  case "$OS" in
    macos) otool -L "$1" | tail -n +2 | awk '{print $1}' | grep -E "^($FF|$DEPS|/opt/homebrew|/usr/local)" || true ;;
    linux) ldd "$1" | awk '/=> \// {print $3}' | grep -E "^($FF/lib/|.*/(libglfw|libdav1d|libopus))" || true ;;
    windows) ldd "$1" | awk '/=> \// {print $3}' | grep -iE "^($FF/bin/|/ucrt64/bin/|/mingw64/bin/)" || true ;;
  esac
}
# licences and notices that travel with every package
notices() {   # notices DIR
  mkdir -p "$1/licenses/ffmpeg"
  cp "$HERE/LICENSE" "$HERE/NOTICE" "$HERE/THIRD_PARTY.md" "$HERE/README.md" "$HERE/RELEASE-NOTES.md" "$1/"
  cp "$HERE/LICENSE-KAVA" "$1/LICENSE-KAVA"
  cp "$HERE/LICENSE-KAAN" "$1/LICENSE-KAAN"
  cp -R "$HERE/LICENSES/." "$1/licenses/"   # includes dav1d.txt and opus.txt (BSD) for the KAVL libraries
  cp "$FF"/share/onair-kaal-ffmpeg/* "$1/licenses/ffmpeg/"
}

case "$OS" in
macos)
  APP="$DIST/OnAir KAAL.app"; FW="$APP/Contents/Frameworks"; BIN="$APP/Contents/MacOS/onair-kaal"
  mkdir -p "$APP/Contents/MacOS" "$FW" "$APP/Contents/Resources"
  cp "$EXE" "$BIN"
  ICON=""; if [ -f "$HERE/app/release/icon.icns" ]; then cp "$HERE/app/release/icon.icns" "$APP/Contents/Resources/icon.icns"; ICON="<key>CFBundleIconFile</key><string>icon</string>"; fi
  cat > "$APP/Contents/Info.plist" <<PL
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundleIdentifier</key><string>dev.on-air.onair-kaal</string>
<key>CFBundleName</key><string>OnAir KAAL</string>
<key>CFBundleDisplayName</key><string>OnAir KAAL</string>
<key>CFBundleExecutable</key><string>onair-kaal</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>CFBundleShortVersionString</key><string>$VER</string>
<key>CFBundleVersion</key><string>$VER</string>
$ICON
<key>LSMinimumSystemVersion</key><string>11.0</string>
<key>NSHighResolutionCapable</key><true/>
<key>NSCameraUsageDescription</key><string>OnAir KAAL sends your camera as KAVL video.</string>
<key>NSMicrophoneUsageDescription</key><string>OnAir KAAL transmits speech from the microphone.</string>
</dict></plist>
PL
  todo=("$BIN"); seen=" "
  while [ ${#todo[@]} -gt 0 ]; do
    f="${todo[0]}"; todo=("${todo[@]:1}")
    for l in $(libs_of "$f"); do
      b=$(basename "$l")
      case "$seen" in *" $b "*) ;; *) seen="$seen$b "; cp -L "$l" "$FW/$b"; chmod u+w "$FW/$b"; todo+=("$FW/$b") ;; esac
      if [ "$f" = "$BIN" ]; then install_name_tool -change "$l" "@executable_path/../Frameworks/$b" "$f"
      else install_name_tool -change "$l" "@loader_path/$b" "$f"; fi
    done
    [ "$f" = "$BIN" ] || install_name_tool -id "@loader_path/$(basename "$f")" "$f"
  done
  # nothing may still point at Homebrew or the build machine
  for f in "$FW"/*.dylib "$BIN"; do if otool -L "$f" | tail -n +2 | grep -qE "$FF|$DEPS|/opt/homebrew|/usr/local"; then echo "package: $f still points outside the bundle"; otool -L "$f"; exit 1; fi; done
  ls "$FW" | grep -q '^libavcodec' || { echo "package: libavcodec was not bundled"; exit 1; }
  for k in libdav1d libopus; do ls "$FW" | grep -q "^$k" || { echo "package: $k was not bundled"; exit 1; }; done
  # the app runs on the oldest macOS that every bundled library supports
  MINOS=$(for f in "$FW"/*.dylib "$BIN"; do otool -l "$f" | awk '/LC_BUILD_VERSION/{b=1} b && /minos/{print $2; b=0}'; done | sort -t. -k1,1n -k2,2n | tail -1)
  if [ -n "$MINOS" ]; then plutil -replace LSMinimumSystemVersion -string "$MINOS" "$APP/Contents/Info.plist"; echo "package: minimum macOS $MINOS"; fi
  for f in "$FW"/*.dylib "$BIN"; do codesign --force --sign - "$f" >/dev/null; done
  notices "$APP/Contents/Resources"
  codesign --force --sign - "$APP" >/dev/null   # ad hoc, hardened runtime off; last, so the signature covers every file
  codesign --verify --deep --strict "$APP"
  cat > "$DIST/READ ME FIRST.txt" <<'TXT'
OnAir KAAL (macOS)

This app is not notarised by Apple (no developer account is involved), so the first time:
  1. Drag "OnAir KAAL.app" to Applications (or anywhere you like).
  2. Right-click (or Control-click) it and choose Open, then press Open in the dialog.
     On macOS 15 or later, if there is no Open button: try to open it once, then System Settings > Privacy & Security > "Open Anyway".
  3. After that it opens with a double-click.
Licences and credits: inside the app (About and credits in Settings) and in OnAir KAAL.app/Contents/Resources.
Based on OnAir by Kristijonas Adomaitis - https://on-air.dev
TXT
  (cd "$DIST" && rm -rf pk && mkdir pk && cp -R "OnAir KAAL.app" "READ ME FIRST.txt" pk/ && ditto -c -k pk "$NAME.zip" && rm -rf pk)
  ;;
linux)
  D="$DIST/$NAME"; mkdir -p "$D/lib"
  command -v patchelf >/dev/null || { echo "package: patchelf is needed (apt install patchelf)"; exit 1; }
  cp "$EXE" "$D/onair-kaal"
  todo=("$D/onair-kaal")
  while [ ${#todo[@]} -gt 0 ]; do
    f="${todo[0]}"; todo=("${todo[@]:1}")
    for l in $(libs_of "$f"); do b=$(basename "$l"); [ -f "$D/lib/$b" ] || { cp -L "$l" "$D/lib/$b"; chmod u+w "$D/lib/$b"; todo+=("$D/lib/$b"); }; done
  done
  patchelf --set-rpath '$ORIGIN/lib' "$D/onair-kaal"
  for f in "$D"/lib/*; do patchelf --set-rpath '$ORIGIN' "$f"; done
  ls "$D/lib" | grep -q '^libavcodec' || { echo "package: libavcodec was not bundled"; exit 1; }
  for k in libdav1d libopus; do ls "$D/lib" | grep -q "^$k" || { echo "package: $k was not bundled"; exit 1; }; done
  notices "$D"
  (cd "$DIST" && tar czf "$NAME.tar.gz" "$NAME")
  ;;
windows)
  D="$DIST/$NAME"; mkdir -p "$D"
  cp "$EXE" "$D/"
  todo=("$D/onair-kaal.exe")
  while [ ${#todo[@]} -gt 0 ]; do
    f="${todo[0]}"; todo=("${todo[@]:1}")
    for l in $(libs_of "$f"); do b=$(basename "$l"); [ -f "$D/$b" ] || { cp -L "$l" "$D/$b"; todo+=("$D/$b"); }; done
  done
  ls "$D" | grep -qi '^avcodec' || { echo "package: avcodec DLL was not bundled"; exit 1; }
  for k in libdav1d libopus; do ls "$D" | grep -qi "^$k" || { echo "package: $k DLL was not bundled"; exit 1; }; done
  # Software graphics for computers without OpenGL 3 (virtual machines, remote desktop): a copy of the program with Mesa's opengl32.dll beside
  # it, so the normal program keeps using the real graphics card. The program starts the copy by itself (app/kaalapp/gl_fallback.cpp).
  MESA=/ucrt64/bin/opengl32.dll
  [ -f "$MESA" ] || { echo "package: Mesa is not installed (pacman -S mingw-w64-ucrt-x86_64-mesa)"; exit 1; }
  S="$D/software-graphics"; mkdir -p "$S"
  cp "$D"/*.exe "$D"/*.dll "$S/"
  cp "$MESA" "$S/"
  todo=("$S/opengl32.dll")
  for g in /ucrt64/bin/libgallium_wgl.dll; do [ -f "$g" ] && { cp "$g" "$S/"; todo+=("$S/$(basename "$g")"); }; done
  while [ ${#todo[@]} -gt 0 ]; do
    f="${todo[0]}"; todo=("${todo[@]:1}")
    for l in $(libs_of "$f"); do b=$(basename "$l"); [ -f "$S/$b" ] || { cp -L "$l" "$S/$b"; todo+=("$S/$b"); }; done
  done
  notices "$D"
  for n in mesa llvm llvm-libs; do   # the licences of the software graphics
    [ -d "/ucrt64/share/licenses/$n" ] && { mkdir -p "$D/licenses/$n"; cp -R "/ucrt64/share/licenses/$n/." "$D/licenses/$n/"; }
  done
  if ls "$D" | grep -qi '^libwinpthread'; then   # the MinGW-w64 winpthreads licence travels with its DLL
    for c in /ucrt64/share/licenses/*winpthreads* /ucrt64/share/licenses/mingw-w64-libraries; do
      [ -e "$c" ] && { mkdir -p "$D/licenses/winpthreads"; cp -R "$c"/. "$D/licenses/winpthreads/" 2>/dev/null || cp "$c" "$D/licenses/winpthreads/"; }
    done
    [ -d "$D/licenses/winpthreads" ] || echo "package: warning: libwinpthread is bundled but its licence text was not found"
  fi
  (cd "$DIST" && { command -v zip >/dev/null && zip -qr "$NAME.zip" "$NAME" || powershell -NoProfile -Command "Compress-Archive -Path '$NAME' -DestinationPath '$NAME.zip'"; })
  ;;
esac
echo "packaged:"
for p in "$DIST"/*.zip "$DIST"/*.tar.gz; do [ -f "$p" ] && echo "  $p $(wc -c < "$p")"; done
exit 0
