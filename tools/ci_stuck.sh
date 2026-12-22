#!/usr/bin/env bash
# SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
# Copyright (C) 2026 Kristijonas Adomaitis
#
# Windows (MSYS2): runs one test program; when it crashes or is not done after <seconds>, prints what every thread is doing (gdb).
#   tools/ci_stuck.sh <seconds> <program> [arguments]          (the program may be ctest: its test programs are looked at too)
#   tools/ci_stuck.sh what                                       what every test program and encoder running now is doing
what() {
  for w in $(powershell -NoProfile -Command "Get-CimInstance Win32_Process | Where-Object { \$_.Name -match 'kaalapp|onair|ffmpeg|SvtAv1' } | ForEach-Object { \$_.ProcessId }" 2>/dev/null | tr -d '\r'); do   # the program itself may be a child of ctest
    echo "--- process $w"
    gdb -batch -p "$w" -ex "thread apply all bt 14" 2>&1 | grep -E "^Thread|^#" | cut -c1-220 | grep -v "libwinpthread\|Rtl\|BaseThreadInit\|wcsrchr" | head -90
  done
  powershell -NoProfile -Command "Get-CimInstance Win32_Process | Where-Object { \$_.Name -match 'ffmpeg|SvtAv1|onair|kaalapp|cmd' } | ForEach-Object { '{0} parent {1}: {2}' -f \$_.ProcessId, \$_.ParentProcessId, \$_.CommandLine }" 2>/dev/null | cut -c1-400 | head -20
}
[ "$1" = what ] && { what; exit 0; }
T="$1"; shift
O="$(mktemp)"; SECONDS=0
exec 3< <(exec sleep $((T + 60)) 2> /dev/null); H=$!              # input and output are pipes, as ctest gives them
"$@" <&3 > >(cat > "$O") 2>&1 & P=$!
while kill -0 $P 2>/dev/null && [ $SECONDS -lt "$T" ]; do sleep 1; done
if kill -0 $P 2>/dev/null; then
  echo "=== not done after $T s: $*"
  what
  kill -9 $P; wait $P 2>/dev/null; R=124
else
  wait $P; R=$?
  echo "=== $* ended with $R after $SECONDS s"
  powershell -NoProfile -Command "Get-CimInstance Win32_Process | Where-Object { \$_.Name -match 'ffmpeg|SvtAv1' } | ForEach-Object { 'left running: {0} parent {1}: {2}' -f \$_.ProcessId, \$_.ParentProcessId, \$_.CommandLine }" 2>/dev/null | cut -c1-300 | head
  if [ $R -gt 100 ] || [ $R -lt 0 ]; then gdb -batch -ex run -ex "bt 30" -ex "info registers rsp rip" --args "$@" 2>&1 | tail -45 | cut -c1-240; fi
fi
grep -v "segment join\|slow write\|sink write" "$O" | tail -40 | cut -c1-240
kill $H 2>/dev/null
exit $R
