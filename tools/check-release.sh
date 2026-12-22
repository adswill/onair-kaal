#!/usr/bin/env bash
# SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
# Copyright (C) 2026 Kristijonas Adomaitis
#
# Release gate (run by .github/workflows/release.yml): the program must still show the Appropriate Legal Notices.
# Fails when the UI no longer calls release::drawAbout(), when the attribution line is missing or changed in the About text
# or in the README, when the licence files are not there, or when KAVA codec source is present.
set -u
cd "$(dirname "$0")/.."
LINE='Based on OnAir by Kristijonas Adomaitis - https://on-air.dev'
fail=0
bad() { echo "check-release: $*"; fail=1; }

grep -rqE 'release::drawAbout[[:space:]]*\(' app --include='*.cpp' --include='*.mm' \
  || bad "no source file under app/ calls release::drawAbout() (the About and credits screen)"
grep -q 'inline void drawAbout' app/release/about.h || bad "app/release/about.h has no drawAbout()"
grep -qF "return \"$LINE\"" app/release/about.h || bad "the attribution line is missing from app/release/about.h: $LINE"
grep -q 'ImGui::TextWrapped("%s", attribution())' app/release/about.h || bad "drawAbout() does not show attribution()"
grep -q 'printVersion' app/kaalapp/main.cpp || bad "--version no longer prints the notices (printVersion)"
for f in LICENSE NOTICE THIRD_PARTY.md LICENSES/Zlib.txt LICENSE-KAVA LICENSE-KAAN; do [ -s "$f" ] || bad "missing $f"; done
grep -qF "$LINE" README.md || bad "README.md does not contain the attribution line"

# The KAVA codec ships as a prebuilt library only (kava/): its source must never be in this repository, e.g. after a sync.
src=$(find app core tests tools cmake kava \( -name kaalvoice -o -name 'music_codec*' -o -name 'music_dsp*' -o -name 'range_coder*' \
  -o -name 'kaal_codec*' -o -name 'kaal_voice*' -o -name 'kv_*.cpp' -o -name 'kv_*.h' \) -print 2>/dev/null)
[ -z "$src" ] || bad "KAVA codec source is present, remove it: $(echo $src)"
for p in macos-arm64 linux-x86_64 windows-ucrt64; do [ -s "kava/lib/$p/libkava.a" ] || bad "missing kava/lib/$p/libkava.a"; done
[ -s "kaan/lib/macos-arm64/libkahy.a" ] || bad "missing kaan/lib/macos-arm64/libkahy.a"   # KAHY-TV: the other platforms are owed, the mode is hidden there
[ -s kava/include/kava.h ] || bad "missing kava/include/kava.h"
# KAAN the same way: prebuilt only, its source (modulator, demodulator, spread, dsp) never in this repository
ksrc=$( { find kaan -name '*.cpp'; grep -rlE 'kaanwide|kSpreadSec' app core tests kaan --include='*.cpp' --include='*.h'; } 2>/dev/null)
[ -z "$ksrc" ] || bad "KAAN source is present, remove it: $(echo $ksrc)"
for p in macos-arm64 linux-x86_64 windows-ucrt64; do [ -s "kaan/lib/$p/libkaan.a" ] || bad "missing kaan/lib/$p/libkaan.a"; [ -s "kaan/lib/$p/libkaanstereo.a" ] || bad "missing kaan/lib/$p/libkaanstereo.a"; [ -s "kaan/lib/$p/libkaantv.a" ] || bad "missing kaan/lib/$p/libkaantv.a"; [ -s "kaan/lib/$p/libkasi.a" ] || bad "missing kaan/lib/$p/libkasi.a"; [ -s "kaan/lib/$p/libkaanvoice.a" ] || bad "missing kaan/lib/$p/libkaanvoice.a"; [ -s "kaan/lib/$p/libkaanamst.a" ] || bad "missing kaan/lib/$p/libkaanamst.a"; done
[ -s kaan/include/kaan/kaan.h ] || bad "missing kaan/include/kaan/kaan.h"; [ -s kaan/include/kaan/voice.h ] || bad "missing kaan/include/kaan/voice.h"; [ -s kaan/include/kaan/amst_stream.h ] || bad "missing kaan/include/kaan/amst_stream.h"
# The closed-source library is named on the About screen, and the licence texts travel with every package.
grep -q 'KAVA audio codec library: closed-source.*LICENSE-KAVA' app/release/about.h || bad "the About text does not say that KAVA is closed-source (LICENSE-KAVA)"
grep -q 'KAAL Source Licence' app/release/about.h || bad "the About text does not name the KAAL Source Licence"
grep -q 'ImGui::TextWrapped("%s", kavaLine())' app/release/about.h || bad "drawAbout() does not show kavaLine()"
for f in LICENSE NOTICE LICENSE-KAVA LICENSE-KAAN; do grep -qE "^[[:space:]]*cp .*\\\$HERE/$f\"" tools/package.sh || bad "tools/package.sh does not copy $f into the packages"; done
# Every file of ours carries the KAAL header: no GPL-3.0-or-later or "OnAir contributors" outside third-party code, the separate KAVL tree, the licence texts and the notes
gpl=$(git grep -IlE 'GPL-3\.0-or-later|OnAir contributors' -- . ':!third_party' ':!kavl' ':!LICENSES' ':!*.md' ':!tools/check-release.sh' ':!LICENSE*' ':!NOTICE' 2>/dev/null)
[ -z "$gpl" ] || bad "these files do not carry the KAAL header (SPDX LicenseRef-KAAL-Source-1.0, Copyright Kristijonas Adomaitis): $(echo $gpl)"
# no absolute path of another checkout in the build files
abs=$(git grep -nE '/Users/|/home/[a-z]+/' -- CMakeLists.txt cmake '*.cmake' 2>/dev/null)
[ -z "$abs" ] || bad "an absolute path in the build files: $(echo $abs)"

[ "$fail" = 0 ] && echo "check-release: ok"
exit "$fail"
