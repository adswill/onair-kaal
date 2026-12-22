#!/usr/bin/env bash
# SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
# Copyright (C) 2026 Kristijonas Adomaitis
#
# Windows (MSYS2): runs one test program; when it crashes or is not done after <seconds>, prints what every thread is doing (gdb).
#   tools/ci_stuck.sh <seconds> <program> [arguments]
T="$1"; shift
O="$(mktemp)"; SECONDS=0
"$@" > "$O" 2>&1 & P=$!
while kill -0 $P 2>/dev/null && [ $SECONDS -lt "$T" ]; do sleep 1; done
if kill -0 $P 2>/dev/null; then
  echo "=== not done after $T s: $*"
  gdb -batch -p "$(cat /proc/$P/winpid)" -ex "thread apply all bt 14" 2>&1 | grep -E "^Thread|^#" | cut -c1-220 | head -150
  ps -W 2>/dev/null | grep -iE "ffmpeg|SvtAv1|onair" | head
  kill -9 $P; wait $P 2>/dev/null; R=124
else
  wait $P; R=$?
  echo "=== $* ended with $R after $SECONDS s"
  if [ $R -gt 100 ] || [ $R -lt 0 ]; then gdb -batch -ex run -ex "bt 30" -ex "info registers rsp rip" --args "$@" 2>&1 | tail -45 | cut -c1-240; fi
fi
grep -v "segment join\|slow write\|sink write" "$O" | tail -40 | cut -c1-240
exit $R
