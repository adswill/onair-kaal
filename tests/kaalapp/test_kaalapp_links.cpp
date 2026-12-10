// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Links in station text: only clean web addresses become links, nothing that could reach the shell.
#undef NDEBUG
#include "rich_text.h"
#include <cassert>
#include <cstdio>
using namespace kaalapp;

int main() {
    const auto p = parseRich("Visit [our site](https://on-air.dev/a?b=1&c=2) or [wiki](http://x.org/A_(b)) today");
    assert(p.size() == 5);
    assert(p[0].text == "Visit " && p[1].text == "our site" && p[1].url == "https://on-air.dev/a?b=1&c=2");
    assert(p[3].url == "http://x.org/A_(b)" && p[4].text == " today");
    for (const char* bad : {"[x](https://a.com/';rm -rf ~;')", "[x](file:///etc/passwd)", "[x](javascript:alert(1))", "[x](https://a.com/ b)",
                            "[x](https://)", "[x](https:///etc)", "[x](https://a.com/`id`)", "[x](https://a.com/\\x)", "[x](https://a.com/\nrm)",
                            "[x](ftp://a.com)", "[x](", "[](https://a.com)", "[x]"}) {
        const auto r = parseRich(bad);
        assert(r.size() == 1 && r[0].url.empty() && r[0].text == bad);
    }
    assert(!safeWebLink(std::string("https://a.com/\0x", 16)) && parseRich("").empty());
    std::puts("OK");
}
