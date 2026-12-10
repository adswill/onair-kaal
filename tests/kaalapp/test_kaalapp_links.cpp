// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Links in station text: only clean web addresses become links, nothing that could reach the shell.
#undef NDEBUG
#include "rich_text.h"
#include <cassert>
#include <cstdio>
using namespace kaalapp;

int main() {
    const auto p = parseRich("Visit https://on-air.dev/a?b=1&c=2, or (see www.x.org) and http://x.org/A_(b).");
    assert(p.size() == 7);
    assert(p[0].text == "Visit " && p[1].text == "https://on-air.dev/a?b=1&c=2" && p[1].url == p[1].text);
    assert(p[3].text == "www.x.org" && p[3].url == "https://www.x.org" && p[5].url == "http://x.org/A_(b)" && p[6].text == ".");
    const auto m = parseRich("go to [link](<test.com>) now, or radio.co.uk/live.");
    assert(m.size() == 5 && m[1].text == "test.com" && m[1].url == "https://test.com" && m[3].url == "https://radio.co.uk/live" && m[4].text == ".");
    assert(parseRich("[x](https://on-air.dev)")[0].text == "https://on-air.dev");
    for (const char* bad : {"e.g. this", "v1.2", "song.mp3", "me@test.com", "[x](<file:///etc>)",
                            "https://a.com/`id`", "https://a.com/\\x", "file:///etc/passwd", "javascript:alert(1)", "https://", "https:///etc",
                            "www.", "ftp://a.com", "abchttps://a.com", "just text"}) {
        const auto r = parseRich(bad);
        assert(r.size() == 1 && r[0].url.empty() && r[0].text == bad);
    }
    // a quote ends the address, so nothing after it can reach the shell
    for (const RichPart& r : parseRich("https://a.com/';rm -rf ~;'")) assert(r.url.empty() || r.url == "https://a.com/");
    assert(!safeWebLink("https://a.com/'x") && !safeWebLink("https://a.com/ b") && !safeWebLink(std::string("https://a.com/\0x", 16)) && parseRich("").empty());
    std::puts("OK");
}
