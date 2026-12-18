#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
#
# Copies the installed libraries the tests of a build load (GLFW, and whatever any test program needs) into <folder>, so that the machines that only run tests need not install anything.
#   tools/ci_testlibs.sh <build folder> <folder>
set -euo pipefail
B="$1"; OUT="$2"
mkdir -p "$OUT"
for t in "$B"/test_*; do
  [ -f "$t" ] || continue
  case "$(uname -s)" in
    Darwin) otool -L "$t" | awk '/\/(opt\/homebrew|usr\/local)\// {print $1}' ;;
    Linux)  ldd "$t" | awk '$2 == "=>" && $3 ~ /^\/(usr\/)?lib/ {print $3}' | grep -vE '/(libc|libm|libdl|librt|libpthread|libgcc_s|libstdc\+\+)\.so' ;;
    *)      ldd "$t" | awk 'tolower($3) ~ /^\/ucrt64\// {print $3}' ;;
  esac || true   # a test that needs nothing extra (grep finds nothing) or is not dynamic (ldd says so) is fine
done | sort -u | while read -r f; do cp -L "$f" "$OUT/"; done
ls "$OUT"
