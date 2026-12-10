// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Links in a station's text: "[name](https://...)". The text comes off the air, so only plain web addresses become links.
#pragma once
#include <cstring>
#include <string>
#include <vector>

namespace kaalapp {

// True for an http or https address made only of characters that are safe to hand to the system's link opener (no quotes, spaces,
// backslashes or control characters).
inline bool safeWebLink(const std::string& u) {
    size_t host = 0;
    if (u.rfind("https://", 0) == 0) host = 8;
    else if (u.rfind("http://", 0) == 0) host = 7;
    if (!host || u.size() <= host || u.size() > 500 || u[host] == '/') return false;
    for (unsigned char c : u)
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || (c && std::strchr("-._~:/?#[]@!$&()*+,;=%", c)))) return false;
    return true;
}

struct RichPart { std::string text, url; };   // url empty: ordinary text

// "[name](address)" with a safe address becomes a link; anything else stays exactly as written.
inline std::vector<RichPart> parseRich(const std::string& s) {
    std::vector<RichPart> out;
    std::string plain;
    for (size_t i = 0; i < s.size();) {
        if (s[i] == '[') {
            const size_t mid = s.find("](", i + 1);
            if (mid != std::string::npos && mid > i + 1) {
                int depth = 0;
                size_t end = mid + 2;
                for (; end < s.size(); end++) {   // an address may hold brackets of its own
                    if (s[end] == '(') depth++;
                    else if (s[end] == ')' && depth-- == 0) break;
                }
                const std::string name = s.substr(i + 1, mid - i - 1);
                const std::string url = end < s.size() ? s.substr(mid + 2, end - mid - 2) : std::string();
                if (name.find('[') == std::string::npos && safeWebLink(url)) {
                    if (!plain.empty()) out.push_back({plain, ""});
                    plain.clear();
                    out.push_back({name, url});
                    i = end + 1;
                    continue;
                }
            }
        }
        plain += s[i++];
    }
    if (!plain.empty()) out.push_back({plain, ""});
    return out;
}

}  // namespace kaalapp
