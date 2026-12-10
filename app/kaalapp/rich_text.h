// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Web addresses in a station's text become links by themselves. The text comes off the air, so only clean addresses do.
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

// "test.com", "radio.co.uk/page": a name, a dot, a common ending. Other words with dots ("e.g.", "v1.2", "song.mp3") stay text.
inline bool bareDomain(const std::string& w) {
    const std::string host = w.substr(0, w.find_first_of("/?#"));
    const size_t dot = host.find_last_of('.');
    if (dot == std::string::npos || dot == 0 || host.find('@') != std::string::npos) return false;
    const std::string tld = host.substr(dot + 1);
    for (const char* t : {"com", "net", "org", "io", "dev", "app", "fm", "radio", "info", "tv", "me", "co", "uk", "lt", "lv", "ee", "de", "fr", "nl", "pl", "es", "it", "se", "no", "fi", "dk", "ch", "at", "be", "ie", "eu", "us", "ca", "au", "nz", "in", "jp", "ae", "br", "za"})
        if (tld == t) return true;
    return false;
}

// The address to open for what was written ("test.com" gets https://), or "" when it is not a web address we open.
inline std::string linkFor(const std::string& word) {
    const bool scheme = word.rfind("http://", 0) == 0 || word.rfind("https://", 0) == 0;
    if (!scheme && !(word.rfind("www.", 0) == 0 && word.size() > 4) && !bareDomain(word)) return "";
    const std::string url = scheme ? word : "https://" + word;
    return safeWebLink(url) ? url : "";
}

// A web address is a link, written plainly or as "[anything](<address>)"; either way the reader sees the address itself.
// Punctuation after it stays ordinary text.
inline std::vector<RichPart> parseRich(const std::string& s) {
    std::vector<RichPart> out;
    std::string plain;
    for (size_t i = 0; i < s.size();) {
        const bool start = i == 0 || std::strchr(" \n\t([<\"'", s[i - 1]);
        if (s[i] == '[') {   // [anything](address) or [anything](<address>)
            const size_t mid = s.find("](", i + 1), close = mid == std::string::npos ? mid : s.find(')', mid + 2);
            if (close != std::string::npos && s.find('[', i + 1) > mid) {
                std::string a = s.substr(mid + 2, close - mid - 2);
                if (a.size() > 1 && a.front() == '<' && a.back() == '>') a = a.substr(1, a.size() - 2);
                const std::string url = linkFor(a);
                if (!url.empty()) {
                    if (!plain.empty()) out.push_back({plain, ""});
                    plain.clear();
                    out.push_back({a, url});
                    i = close + 1;
                    continue;
                }
            }
        }
        if (start) {
            size_t end = s.find_first_of(" \n\t<>\"'", i);
            if (end == std::string::npos) end = s.size();
            while (end > i) {
                const char c = s[end - 1];
                const std::string w = s.substr(i, end - i);
                const bool closing = c == ')' && w.find('(') == std::string::npos;   // "(see www.a.com)", not "wiki/A_(b)"
                if (!closing && !std::strchr(".,!?;:]", c)) break;
                end--;
            }
            const std::string word = s.substr(i, end - i);
            const std::string url = linkFor(word);
            if (!url.empty()) {
                if (!plain.empty()) out.push_back({plain, ""});
                plain.clear();
                out.push_back({word, url});
                i = end;
                continue;
            }
        }
        plain += s[i++];
    }
    if (!plain.empty()) out.push_back({plain, ""});
    return out;
}

}  // namespace kaalapp
