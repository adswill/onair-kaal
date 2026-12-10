// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Synced lyrics: .lrc reading, the packed form, and which line is current.
#undef NDEBUG
#include "lyrics.h"
#include <cassert>
#include <cstdio>
using namespace kaalapp;

int main() {
    Lyrics l;
    l.lines = parseLrc("[ar:Someone]\r\n[00:12.50] First line\n[00:30.00][01:30.00]Chorus\nno time here\n[00:20.00]Second\n[00:99.00]bad\n[broken\n");
    assert(l.lines.size() == 4);
    assert(l.lines[0].text == "First line" && l.lines[1].text == "Second" && l.lines[2].text == "Chorus" && l.lines[3].at == 90);
    assert(l.lineAt(0) == -1 && l.lineAt(12.5) == 0 && l.lineAt(25) == 1 && l.lineAt(1000) == 3);
    assert(parseLrc("[offset:500]\n[00:10.00]x\n")[0].at == 9.5);
    l.song = 7;
    const Lyrics b = unpackLyrics(packLyrics(l));
    assert(b.song == 7 && b.lines.size() == 4 && b.lines[0].at == 12.5 && b.lines[2].text == "Chorus");
    Lyrics big;
    for (int i = 0; i < 900; i++) big.lines.push_back({i * 1.0, std::string(80, 'a')});
    assert(packLyrics(big).size() <= kMaxLyricsBytes && !unpackLyrics(packLyrics(big)).empty());
    assert(unpackLyrics("").empty() && unpackLyrics("garbage").empty() && lyricsFor("/nonexistent/a.mp3").empty() && lyricsFor("noext").empty());
    std::puts("OK");
}
