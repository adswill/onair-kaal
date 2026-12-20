#!/bin/sh
# SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
# Copyright (C) 2026 Kristijonas Adomaitis
# Builds and tests the KAAL app on this machine.
#   tools/kaal_test.sh          the fast tier (label fast, tests/fast.txt): every test about 2 s or less, a few seconds in all (same as the check target)
#   tools/kaal_test.sh --all    every test except the real-time soak tests (about a minute and a half)
#   tools/kaal_test.sh --soak   everything, as CI runs it (the soak tests wait on the clock: a few minutes)
set -e
cd "$(dirname "$0")/.."
B=${KAAL_BUILD_DIR:-build-perf}
CORES=$(sysctl -n hw.ncpu 2>/dev/null || nproc)
[ -f "$B/CMakeCache.txt" ] || cmake -S . -B "$B" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo > /dev/null
nice cmake --build "$B" -j "$CORES" > "$B/build.log" 2>&1 || { grep -nE 'error|undefined' "$B/build.log" | head -40; exit 1; }
case "$1" in
  --all)  ctest --test-dir "$B" -LE 'soak|sweep' -j "$CORES" --output-on-failure ;;
  --soak) ctest --test-dir "$B" -LE sweep -j "$CORES" --output-on-failure ;;
  *)  ctest --test-dir "$B" -L fast -j "$CORES" --timeout 60 --output-on-failure ;;   # the fast tier (tests/fast.txt): every area, a few seconds
esac
