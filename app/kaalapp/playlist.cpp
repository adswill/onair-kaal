// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#include "playlist.h"
#include "dect2/common/incognito.h"
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include "dect2/common/u8file.h"
#include <fstream>
#include <sstream>

namespace kaalapp {

namespace fs = std::filesystem;

namespace {
// Paths are UTF-8 everywhere in the program; Windows would read them in the local code page and lose any name with accents.
fs::path u8(const std::string& s) { return dect2::u8file(s); }
std::string str(const fs::path& p) { const std::u8string s = p.u8string(); return std::string(s.begin(), s.end()); }
}  // namespace

std::string cutText(std::string s, size_t n) {
    for (char& c : s) if (c == '\n' || c == '\r' || c == '\t') c = ' ';
    if (s.size() <= n) return s;
    size_t k = n;
    while (k > 0 && ((unsigned char)s[k] & 0xC0) == 0x80) k--;   // do not stop inside a multi-byte character
    s.resize(k);
    return s;
}

std::string fileStem(const std::string& path) {
    const size_t cut = path.find_last_of("/\\");
    std::string f = cut == std::string::npos ? path : path.substr(cut + 1);
    const size_t dot = f.find_last_of('.');
    if (dot != std::string::npos && dot > 0) f.resize(dot);
    return f;
}

std::string trackLabel(const std::string& path, const std::string& title) {
    std::string t = title;
    while (!t.empty() && std::isspace((unsigned char)t.back())) t.pop_back();
    size_t a = 0;
    while (a < t.size() && std::isspace((unsigned char)t[a])) a++;
    t = t.substr(a);
    return t.empty() ? fileStem(path) : t;
}

std::string serviceNameFor(const SlotConfig& c, const std::string& path, const std::string& title) {
    if (c.useFileName && !path.empty()) return cutText(trackLabel(path, title), kServiceNameMax);
    return cutText(c.serviceName, kServiceNameMax);
}

std::string nowPlayingFor(const std::string& path, const std::string& title, const std::string& artist) {
    if (path.empty()) return "";
    const std::string label = trackLabel(path, title);
    // a title or file name that already names the artist is left alone
    const bool add = artist.find_first_not_of(" \t") != std::string::npos && label.find(artist) == std::string::npos;
    return cutText(add ? artist + " - " + label : label, kNowPlayingMax);
}

std::string nowPlayingFromFile(const std::string& path) {
    FILE* f = dect2::u8fopen(path, "rb");
    if (!f) return "";
    char buf[1024];
    const size_t n = std::fread(buf, 1, sizeof buf, f);
    std::fclose(f);
    std::string s(buf, n);
    if (s.rfind("\xEF\xBB\xBF", 0) == 0) s.erase(0, 3);   // Windows Notepad's mark
    for (size_t a = 0; a < s.size();) {
        size_t e = s.find_first_of("\r\n", a);
        if (e == std::string::npos) e = s.size();
        const size_t from = s.find_first_not_of(" \t", a);
        if (from < e) return cutText(s.substr(from, s.find_last_not_of(" \t", e - 1) + 1 - from), kNowPlayingMax);
        a = e + 1;
    }
    return "";
}

std::string beaconTextFor(const std::string& service, const std::string& np) {
    if (service.empty()) return cutText(np, 100);
    if (np.empty()) return cutText(service, 100);
    return cutText(service + ": " + np, 100);
}

void SlotConfig::sanitize() {
    serviceName = cutText(serviceName, kServiceNameMax);
    callsign = cutText(callsign, kSlotCallsignMax);
    nowPlaying = cutText(nowPlaying, kNowPlayingMax);
    if (dataPort < 0 || dataPort > 65535) dataPort = 0;
    if (earlyKbps != kEarlySameKbps && earlyKbps != 4 && earlyKbps != 8 && earlyKbps != 16 && earlyKbps != 32 && earlyKbps != 72 && earlyKbps != 128) earlyKbps = 0;
    for (char& c : url) if (c == '\n' || c == '\r') c = ' ';
    url = cutText(url, 1000);
    if (tracks.size() > kMaxTracks) tracks.resize(kMaxTracks);
    for (auto& t : tracks) for (char& c : t) if (c == '\n' || c == '\r') c = ' ';
    const int r = (int)repeat;
    if (r < 0 || r > 2) repeat = RepeatMode::List;
}

std::vector<size_t> playOrder(size_t n, bool shuffle, uint32_t seed, uint32_t round) {
    std::vector<size_t> o(n);
    for (size_t i = 0; i < n; i++) o[i] = i;
    if (!shuffle || n < 2) return o;
    uint64_t x = (((uint64_t)seed << 32) | (uint32_t)(round * 2654435761u + 0x9E3779B9u)) | 1;   // xorshift64*, the same on every platform
    auto rnd = [&x]() { x ^= x >> 12; x ^= x << 25; x ^= x >> 27; return x * 2685821657736338717ull; };
    for (size_t i = n - 1; i > 0; i--) std::swap(o[i], o[(size_t)(rnd() % (i + 1))]);
    return o;
}

std::vector<size_t> roundOrder(size_t n, bool shuffle, uint32_t seed, int64_t round) {
    if (!shuffle || n < 3 || round <= 0) return playOrder(n, shuffle, seed, 0);
    std::vector<size_t> o = playOrder(n, true, seed, (uint32_t)round);
    if (o[0] == playOrder(n, true, seed, (uint32_t)(round - 1)).back()) std::swap(o[0], o[1]);   // never changes the last song, so the next round can look at playOrder too
    return o;
}

int findTrack(const std::vector<std::string>& tracks, const std::string& path, int near) {
    int best = -1;
    for (int i = 0; i < (int)tracks.size(); i++)
        if (tracks[(size_t)i] == path && (best < 0 || std::abs(i - near) < std::abs(best - near))) best = i;
    return best;
}

PlaylistCursor::PlaylistCursor(size_t n, bool shuffle, uint32_t seed, RepeatMode repeat, std::function<bool(size_t)> usable)
    : n_(n), shuffle_(shuffle), seed_(seed), repeat_(repeat), usable_(std::move(usable)), order_(roundOrder(n, shuffle, seed, 0)) {}

// moves from pos in direction dir to the first usable track; wraps in the repeat modes; -1 and finished when there is none
int PlaylistCursor::land(long pos, int dir) {
    const int from = cur_;
    int64_t round = round_, sameRound = 0;
    long samePos = -1;   // the song that is playing, met again in another round: only when there is no other
    std::vector<size_t> order = order_;
    const auto stand = [&](long p) { pos_ = p; cur_ = (int)order_[(size_t)p]; return cur_; };
    for (size_t tries = 0; n_ > 0 && tries <= 2 * n_; tries++) {
        if (pos >= (long)n_) {
            if (repeat_ == RepeatMode::Once) break;
            pos = 0; order = roundOrder(n_, shuffle_, seed_, ++round);
        } else if (pos < 0) {
            pos = (long)n_ - 1; order = roundOrder(n_, shuffle_, seed_, --round);   // before the first: the last one of the round before
        }
        const size_t idx = order[(size_t)pos];
        if (!usable_ || usable_(idx)) {
            if ((int)idx != from || round == round_) { round_ = round; order_ = std::move(order); return stand(pos); }
            if (samePos < 0) { samePos = pos; sameRound = round; }
        }
        pos += dir;
    }
    if (samePos >= 0) { round_ = sameRound; order_ = roundOrder(n_, shuffle_, seed_, round_); return stand(samePos); }
    finished_ = true; cur_ = -1;
    return -1;
}

int PlaylistCursor::start() { finished_ = false; cur_ = -1; round_ = 0; order_ = roundOrder(n_, shuffle_, seed_, 0); return land(0, 1); }

void PlaylistCursor::jumpTo(size_t idx) {
    for (size_t p = 0; p < order_.size(); p++)
        if (order_[p] == idx) { pos_ = (long)p; cur_ = (int)idx; finished_ = false; return; }
}

int PlaylistCursor::next(bool manual) {
    if (finished_ || pos_ < 0) return -1;
    if (repeat_ == RepeatMode::One && !manual) return cur_;
    return land(pos_ + 1, 1);
}

int PlaylistCursor::prev() {
    if (pos_ < 0) return -1;
    if (finished_) { finished_ = false; return land(pos_, -1); }
    return land(pos_ - 1, -1);
}

int PlaylistCursor::peekNext() const {
    if (finished_ || pos_ < 0) return -1;
    if (repeat_ == RepeatMode::One) return cur_;
    PlaylistCursor c = *this;
    return c.land(pos_ + 1, 1);
}

std::vector<int> PlaylistCursor::peekAhead(size_t k) const {
    std::vector<int> out;
    if (finished_ || pos_ < 0) return out;
    PlaylistCursor c = *this;
    for (size_t i = 0; i < k; i++) {
        const int t = c.next(false);
        if (t < 0) break;
        out.push_back(t);
    }
    return out;
}

std::vector<std::string> parseM3u8(const std::string& text, const std::string& baseDir) {
    std::vector<std::string> out;
    std::istringstream in(text);
    bool first = true;
    for (std::string line; std::getline(in, line);) {
        if (first && line.compare(0, 3, "\xEF\xBB\xBF") == 0) line.erase(0, 3);
        first = false;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
        size_t a = 0;
        while (a < line.size() && (line[a] == ' ' || line[a] == '\t')) a++;
        line.erase(0, a);
        if (line.empty() || line[0] == '#') continue;
        const bool absolute = line[0] == '/' || (line.size() > 2 && line[1] == ':' && (line[2] == '\\' || line[2] == '/'));
        out.push_back(absolute || baseDir.empty() ? line : str((u8(baseDir) / u8(line)).lexically_normal()));
        if (out.size() >= kMaxTracks) break;
    }
    return out;
}

std::string saveM3u8Text(const std::vector<std::string>& tracks) {
    std::string o = "#EXTM3U\n";
    for (const auto& t : tracks) o += t + "\n";
    return o;
}

bool loadM3u8File(const std::string& file, std::vector<std::string>& tracks, std::string& err) {
    std::ifstream f(u8(file), std::ios::binary);
    if (!f) { err = "cannot read " + file; return false; }
    std::stringstream b;
    b << f.rdbuf();
    tracks = parseM3u8(b.str(), str(u8(file).parent_path()));
    return true;
}

bool saveM3u8File(const std::string& file, const std::vector<std::string>& tracks, std::string& err) {
    dect2::SaveStream f(file, std::ios::binary | std::ios::trunc);
    if (!f) { err = "cannot write " + file; return false; }
    f << saveM3u8Text(tracks);
    if (!f) { err = "writing " + file + " failed"; return false; }
    return true;
}

bool isAudioFile(const std::string& path) {
    std::string e = str(u8(path).extension());
    for (char& c : e) c = (char)std::tolower((unsigned char)c);
    return e == ".wav" || e == ".flac" || e == ".mp3" || e == ".ogg" || e == ".oga" || e == ".opus" || e == ".mka" || e == ".aiff" || e == ".aif" || e == ".m4a" || e == ".aac";
}

std::vector<std::string> listAudioFolder(const std::string& dir) {
    std::vector<std::string> out;
    std::error_code ec;
    for (fs::directory_iterator it(u8(dir), ec), end; !ec && it != end; it.increment(ec)) {
        if (it->is_regular_file(ec) && isAudioFile(str(it->path()))) out.push_back(str(it->path()));
    }
    auto low = [](std::string s) { for (char& c : s) c = (char)std::tolower((unsigned char)c); return s; };
    std::sort(out.begin(), out.end(), [&](const std::string& a, const std::string& b) {
        const std::string la = low(str(u8(a).filename())), lb = low(str(u8(b).filename()));
        return la != lb ? la < lb : a < b;
    });
    if (out.size() > kMaxTracks) out.resize(kMaxTracks);
    return out;
}

bool trackExists(const std::string& path) {
    std::error_code ec;
    return fs::is_regular_file(u8(path), ec);
}

}  // namespace kaalapp
