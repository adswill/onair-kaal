@echo off
rem SPDX-License-Identifier: GPL-3.0-or-later
rem Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
rem
rem Windows: installs the build tools in MSYS2 (https://www.msys2.org, install it first, default folder C:\msys64) and runs build-kaal.sh.
rem   build-kaal.bat [options of build-kaal.sh, e.g. --quick]
setlocal
set "MSYS=C:\msys64"
if not exist "%MSYS%\usr\bin\bash.exe" (
  echo MSYS2 was not found in %MSYS%. Install it from https://www.msys2.org and run this file again.
  exit /b 1
)
set "MSYSTEM=UCRT64"
set "CHERE_INVOKING=1"
"%MSYS%\usr\bin\bash.exe" -lc "pacman -S --needed --noconfirm git zip make diffutils mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-cmake mingw-w64-ucrt-x86_64-ninja mingw-w64-ucrt-x86_64-pkgconf mingw-w64-ucrt-x86_64-ffmpeg mingw-w64-ucrt-x86_64-glfw && cd \"$(cygpath -u '%~dp0')\" && ./build-kaal.sh %*"
exit /b %ERRORLEVEL%
