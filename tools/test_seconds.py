#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
"""Writes tests/seconds.txt from ctest output: tools/test_seconds.py [--alone name,name...] log... (the longest time of a test counts)."""
import re, sys, pathlib
args = sys.argv[1:]
path = pathlib.Path(__file__).resolve().parent.parent / "tests" / "seconds.txt"
old = [l.split() for l in path.read_text().splitlines() if l and l[0] != "#"] if path.exists() else []
alone = {l[0] for l in old if len(l) > 2}
if args[:1] == ["--alone"]:
    alone = set(args[1].split(","))
    args = args[2:]
sec = {}
for f in args:
    for m in re.finditer(r"Test +#\d+: (\S+) \.*\s*(?:Passed|\*\*\*\w+).*?([\d.]+) sec", open(f, errors="replace").read()):
        sec[m[1]] = max(sec.get(m[1], 0), float(m[2]))
with path.open("w", newline="\n") as o:
    o.write("# Seconds each test takes on a build machine, \"alone\" when nothing may run beside it (tools/test_seconds.py writes this file from ctest logs).\n")
    for n in sorted(sec):
        o.write(f"{n} {max(1, round(sec[n]))}{' alone' if n in alone else ''}\n")
print(len(sec), "tests,", round(sum(sec.values())), "s")
