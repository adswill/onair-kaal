#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
# Builds and tests the KAAL app on this machine.
#   tools/kaal_test.sh          the app's quick tests, one short case of each receive simulation and the codec tests under 7 s (about 15 s)
#   tools/kaal_test.sh --all    every test except the real-time soak tests (about a minute and a half)
#   tools/kaal_test.sh --soak   everything, as CI runs it (the soak tests wait on the clock: a few minutes)
set -e
cd "$(dirname "$0")/.."
B=${KAAL_BUILD_DIR:-build-perf}
CORES=$(sysctl -n hw.ncpu 2>/dev/null || nproc)
[ -f "$B/CMakeCache.txt" ] || cmake -S . -B "$B" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo > /dev/null
nice cmake --build "$B" -j "$CORES" > "$B/build.log" 2>&1 || { grep -nE 'error|undefined' "$B/build.log" | head -40; exit 1; }
case "$1" in
  --all)  ctest --test-dir "$B" -LE soak -j "$CORES" --output-on-failure ;;
  --soak) ctest --test-dir "$B" -j "$CORES" --output-on-failure ;;
  *)  # the two sets side by side (ctest cannot pick by label or name in one call)
      SLOWCORE='^test_kaalm_(multislot|gen_speed|aided|narrow|rx_e2e|mixed|wideclass|widths)$'
      ctest --test-dir "$B" -R '^test_kaalm_' -E "$SLOWCORE" -j 4 --output-on-failure > "$B/core_fast.log" 2>&1 & core=$!
      app=0; ctest --test-dir "$B" -L fast -j "$CORES" --output-on-failure || app=1
      corerc=0; wait $core || corerc=1
      grep -E 'tests passed|Total Test time' "$B/core_fast.log" | sed 's/^/codec: /'
      [ $corerc = 0 ] || { grep -A40 -E 'Failed|\*\*\*' "$B/core_fast.log" | head -60; }
      [ $app = 0 ] && [ $corerc = 0 ] ;;
esac
