#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
#
# Splits the tests of a build over several machines, by the time each takes (tests/seconds.txt), so that all machines end at about the same time.
#   tools/ci_shares.sh <build folder> <machines> <cores of each>
# writes <build folder>/share_N.txt for ctest -R (a pattern of exactly those test names, so -L / -LE can narrow it further), N = 1 .. machines. Every test is in exactly one share; a test that is not in the list counts as 10 s.
set -euo pipefail
B="$1"; COUNT="$2"; CORES="$3"
HERE="$(cd "$(dirname "$0")/.." && pwd)"
LIST="$(ctest --test-dir "$B" -N | tr -d '\r' | sed -nE 's/^ *Test +#([0-9]+): ([^ ]+).*/\1 \2/p')"
TOTAL="$(printf '%s\n' "$LIST" | grep -c .)"
rm -f "$B"/share_*.txt
printf '%s\n' "$LIST" | awk -v cores="$CORES" '
  NR == FNR { if ($0 !~ /^#/ && NF) { sec[$1] = $2; alone[$1] = ($3 == "alone") } next }
  { s = ($2 in sec) ? sec[$2] : 10; print ((($2 in alone) && alone[$2]) ? s : s / cores), $1, $2 }' "$HERE/tests/seconds.txt" - |
  sort -k1,1gr -k2,2n |
  awk -v n="$COUNT" -v dir="$B" '
    { b = 1; for (i = 2; i <= n; i++) if (load[i] + 0 < load[b] + 0) b = i; load[b] += $1; ids[b] = ids[b] (k[b] ? "|" : "") $3; k[b]++ }
    END { for (i = 1; i <= n; i++) { printf "^(%s)$\n", (k[i] ? ids[i] : "no tests") > (dir "/share_" i ".txt"); printf "share %d: %d tests, about %.0f s\n", i, k[i], load[i] } }'
GOT="$(for f in "$B"/share_*.txt; do ctest --test-dir "$B" -N -R "$(cat "$f")" | tr -d '\r' | sed -nE 's/^ *Test +#[0-9]+: ([^ ]+).*/\1/p'; done | sort | uniq | wc -l | tr -d ' ')"
[ "$GOT" = "$TOTAL" ] || { echo "the shares hold $GOT of $TOTAL tests"; exit 1; }
echo "$TOTAL tests in $COUNT shares"
