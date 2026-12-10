// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Synced lyrics: reads a .lrc file ("[01:23.45]words"), packs it small for the air, and says which line is being sung.
#pragma once
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace kaalapp {

constexpr size_t kMaxLyricsBytes = 6000;   // a long song is about 3000

struct LyricLine { double at = 0; std::string text; };   // seconds from the start of the song
struct Lyrics {
    int song = 0;                    // the guide's play counter of the song they belong to
    std::vector<LyricLine> lines;    // in time order
    bool empty() const { return lines.empty(); }
    // The line being sung `sec` into the song, -1 before the first one.
    int lineAt(double sec) const {
        int n = -1;
        for (size_t i = 0; i < lines.size() && lines[i].at <= sec; i++) n = (int)i;
        return n;
    }
};

// A line may carry several times ("[00:10.00][01:10.00]chorus"); tags such as [ar:...] are skipped, "[offset:ms]" is honoured.
inline std::vector<LyricLine> parseLrc(const std::string& file) {
    std::vector<LyricLine> out;
    double offset = 0;
    size_t pos = 0;
    while (pos < file.size() && out.size() < 1000) {
        size_t end = file.find('\n', pos);
        if (end == std::string::npos) end = file.size();
        std::string line = file.substr(pos, end - pos);
        pos = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        std::vector<double> times;
        size_t at = line.find('[');
        if (at == std::string::npos) continue;
        while (at < line.size() && line[at] == '[') {
            const size_t close = line.find(']', at);
            if (close == std::string::npos) break;
            const std::string tag = line.substr(at + 1, close - at - 1);
            int m = 0;
            double s = 0;
            if (std::sscanf(tag.c_str(), "%d:%lf", &m, &s) == 2 && m >= 0 && s >= 0 && s < 60) times.push_back(m * 60 + s);
            else if (tag.rfind("offset:", 0) == 0) offset = std::atof(tag.c_str() + 7) / 1000;
            at = close + 1;
        }
        std::string text = at < line.size() ? line.substr(at) : std::string();
        while (!text.empty() && text.front() == ' ') text.erase(0, 1);
        for (double t : times) out.push_back({std::max(0.0, t - offset), text});
    }
    std::stable_sort(out.begin(), out.end(), [](const LyricLine& a, const LyricLine& b) { return a.at < b.at; });
    return out;
}

// On the air: the song number, then one "tenths words" line each. Whole lines only, up to kMaxLyricsBytes.
inline std::string packLyrics(const Lyrics& l) {
    std::string out = std::to_string(l.song) + "\n";
    for (const LyricLine& x : l.lines) {
        const std::string row = std::to_string((long)(x.at * 10 + 0.5)) + " " + x.text.substr(0, 120) + "\n";
        if (out.size() + row.size() > kMaxLyricsBytes) break;
        out += row;
    }
    return out;
}

inline Lyrics unpackLyrics(const std::string& s) {
    Lyrics l;
    size_t pos = s.find('\n');
    if (pos == std::string::npos) return l;
    l.song = std::atoi(s.c_str());
    for (pos++; pos < s.size();) {
        size_t end = s.find('\n', pos);
        if (end == std::string::npos) break;
        const size_t space = s.find(' ', pos);
        if (space != std::string::npos && space < end) l.lines.push_back({std::atol(s.c_str() + pos) / 10.0, s.substr(space + 1, end - space - 1)});
        pos = end + 1;
    }
    return l;
}

// The lyrics beside a song (same name, .lrc). Empty when there is no such file.
inline std::vector<LyricLine> lyricsFor(const std::string& songPath) {
    const size_t dot = songPath.find_last_of('.');
    const size_t slash = songPath.find_last_of("/\\");
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) return {};
    std::ifstream f(songPath.substr(0, dot) + ".lrc", std::ios::binary);
    if (!f) return {};
    std::string text(64 * 1024, '\0');
    f.read(&text[0], (std::streamsize)text.size());
    text.resize((size_t)f.gcount());
    if (text.rfind("\xEF\xBB\xBF", 0) == 0) text.erase(0, 3);
    return parseLrc(text);
}

}  // namespace kaalapp
