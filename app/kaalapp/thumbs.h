// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// onair-kaal: the small covers of the songs in "Up next". One record per service in the picture carousel: [count], then for every song
// [title length][title][JPEG length, 2 bytes][JPEG]. Receivers before 1.5 skip it.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace kaalapp {

constexpr int kThumbSide = 40;              // pixels
constexpr size_t kThumbMaxTitle = 40;       // the guide cuts titles here too
constexpr int kThumbIdBit = 0x1000;         // picture ids 0x1000 .. 0x1FFF

struct Thumb {
    std::string title;
    std::vector<uint8_t> jpeg;
};

inline std::vector<uint8_t> packThumbs(const std::vector<Thumb>& list) {
    std::vector<uint8_t> out{0};
    for (const Thumb& t : list) {
        if (out[0] >= 8 || t.jpeg.empty() || t.jpeg.size() > 65535) continue;
        const std::string title = t.title.substr(0, kThumbMaxTitle);
        out.push_back((uint8_t)title.size());
        out.insert(out.end(), title.begin(), title.end());
        out.push_back((uint8_t)(t.jpeg.size() >> 8));
        out.push_back((uint8_t)t.jpeg.size());
        out.insert(out.end(), t.jpeg.begin(), t.jpeg.end());
        out[0]++;
    }
    return out;
}

inline std::vector<Thumb> unpackThumbs(const std::vector<uint8_t>& d) {
    std::vector<Thumb> out;
    size_t at = 1;
    for (int i = 0; !d.empty() && i < d[0] && i < 8; i++) {
        if (at >= d.size()) break;
        const size_t n = d[at++];
        if (at + n + 2 > d.size()) break;
        Thumb t;
        t.title.assign(d.begin() + (long)at, d.begin() + (long)(at + n));
        at += n;
        const size_t len = (size_t)d[at] << 8 | d[at + 1];
        at += 2;
        if (!len || at + len > d.size()) break;
        t.jpeg.assign(d.begin() + (long)at, d.begin() + (long)(at + len));
        at += len;
        out.push_back(std::move(t));
    }
    return out;
}

// The cover of a song in the list: titles are compared as far as the shorter one goes (the guide may have cut it).
inline const Thumb* thumbFor(const std::vector<Thumb>& list, const std::string& title) {
    for (const Thumb& t : list) {
        const size_t n = t.title.size() < title.size() ? t.title.size() : title.size();
        if (n && (t.title.size() == title.size() || n >= 20) && t.title.compare(0, n, title, 0, n) == 0) return &t;
    }
    return nullptr;
}

}  // namespace kaalapp
