// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// onair-kaal early copy: a second source plays the same list ahead of the main one, so that a listener can skip. Here: the play order, the lead,
// the song numbers and the place of the songs in the packets. Generated tones, no sound device.
#include "playlist_source.h"
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <unistd.h>

static int fails = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

namespace fs = std::filesystem;
using namespace kaalapp;

constexpr int kRate = 8000, kPacket = 10880, kBlock = 12 * 2 * kPacket;   // 1.36 s a packet; a block is a segment of 12 superframes

static void tone(const std::string& path, double hz, int frames) {
    std::ofstream f(path, std::ios::binary);
    auto w32 = [&](uint32_t v) { f.write((const char*)&v, 4); };
    auto w16 = [&](uint16_t v) { f.write((const char*)&v, 2); };
    const uint32_t bytes = (uint32_t)frames * 4;
    f.write("RIFF", 4); w32(36 + bytes); f.write("WAVEfmt ", 8); w32(16); w16(1); w16(2); w32(kRate); w32(kRate * 4); w16(4); w16(16);
    f.write("data", 4); w32(bytes);
    for (int i = 0; i < frames; i++) { const uint16_t v = (uint16_t)(int16_t)std::lround(8000 * std::cos(2 * M_PI * hz * i / kRate)); w16(v); w16(v); }
}

struct Pair {
    PlaylistSource main, early;
    std::vector<float> m, e;   // everything pulled
    explicit Pair(const SlotConfig& c) : main(c, kRate), early(c, kRate) { early.runAheadOf(&main); main.alignTo(&early, kPacket); }
    void blocks(int n) {
        for (; n > 0; n--) {
            for (auto [src, out] : {std::pair{&main, &m}, std::pair{&early, &e}}) {
                out->resize(out->size() + 2 * kBlock);
                src->pull(out->data() + out->size() - 2 * kBlock, kBlock);
            }
        }
    }
    std::map<int64_t, double> leads() const {   // seconds, of every song both have played under one number
        std::map<int64_t, double> l;
        for (const auto& a : main.starts()) for (const auto& b : early.starts()) if (a.number == b.number && a.path == b.path) l[a.number] = (a.frame - b.frame) / kRate;
        return l;
    }
    bool samePcm(int64_t number, double seconds) const {   // the song sounds the same in both, from its first frame
        for (const auto& a : main.starts()) for (const auto& b : early.starts()) {
            if (a.number != number || b.number != number) continue;
            const size_t n = (size_t)(seconds * kRate) * 2, x = (size_t)a.frame * 2, y = (size_t)b.frame * 2;
            return x + n <= m.size() && y + n <= e.size() && std::equal(m.begin() + (long)x, m.begin() + (long)(x + n), e.begin() + (long)y);
        }
        return false;
    }
};

int main() {
    const fs::path dir = fs::temp_directory_path() / ("kaalapp_skip_test_" + std::to_string((long)getpid()));
    fs::create_directories(dir);
    SlotConfig c;
    const int lengths[] = {1003001, 1500007, 1234567, 1100003, 1700001, 1307777};   // 125 to 213 s, no whole packets
    for (int i = 0; i < 6; i++) {
        c.tracks.push_back((dir / ("song" + std::to_string(i) + ".wav")).string());
        tone(c.tracks.back(), 200 + 100 * i, lengths[i]);
    }
    for (bool shuffle : {false, true}) {   // the lead stays the same over the songs, the order is the same
        c.shuffle = shuffle;
        c.seed = 5;
        Pair p(c);
        p.blocks(45);   // 1469 s: more than one round
        const auto l = p.leads();
        CHECK(l.size() >= 5);
        const double lead = l.empty() ? 0 : l.begin()->second;
        CHECK(lead >= PlaylistSource::kEarlyLeadSec && lead < 480);
        for (const auto& [n, s] : l) CHECK(s == lead);
        CHECK(std::fmod(lead * kRate, kPacket) == 0);
        const auto a = p.main.starts(), b = p.early.starts();
        CHECK(b[0].number == 3);   // no song lasts 240 s: two songs ahead
        for (size_t i = 0; i < a.size(); i++) CHECK(a[i].number == (int64_t)i + 1);
        for (size_t i = 0; i < b.size(); i++) CHECK(b[i].number == b[0].number + (int64_t)i);
        for (const auto& [n, s] : l) if (n < 6) CHECK(p.samePcm(n, 120));
        // only one gap: before the first song that was already sent early
        for (size_t i = 1; i < a.size(); i++) {
            const double gap = a[i].frame - a[i - 1].frame - lengths[(size_t)std::stoi(fs::path(a[i - 1].path).stem().string().substr(4))];
            CHECK(a[i].number == b[0].number ? gap >= 0 && gap < kPacket : gap == 0);
        }
        CHECK(p.main.guideSchedule().tracks[0].counter == (uint16_t)a.back().number || p.main.guideSchedule().tracks.size() > 1);
    }
    c.shuffle = false;
    {   // the sender's Next button
        Pair p(c);
        p.blocks(9);   // song 3 (index 2) is early since 0; the main source is in song 2
        CHECK(p.main.songNumber() == 2);
        const size_t at = p.m.size() / 2;
        p.main.skip();
        p.blocks(1);
        CHECK(p.main.songNumber() == 3);   // at once, up to a packet of silence
        const auto s = p.main.starts().back();
        CHECK(s.frame >= (double)at && s.frame < (double)at + kPacket);
        p.blocks(4);
        CHECK(p.samePcm(3, 100));
        CHECK(std::fmod(p.leads()[3] * kRate, kPacket) == 0);
    }
    {   // Next soon after Next uses the lead up: the early source leaves one song out at its next song
        Pair p(c);
        p.blocks(9);
        for (int i = 0; i < 3; i++) { p.main.skip(); p.blocks(1); }
        CHECK(p.main.songNumber() == 5 && p.early.starts().back().number == 5);
        const double left = p.leads()[5];
        CHECK(left > 0 && left < PlaylistSource::kEarlyMinLeadSec);
        p.blocks(40);
        const auto b = p.early.starts();
        bool out = false;
        for (size_t i = 1; i < b.size(); i++) { CHECK(b[i].number - b[i - 1].number <= 2); out = out || b[i].number - b[i - 1].number == 2; }
        CHECK(out);
        const auto l = p.leads();
        CHECK(l.rbegin()->second >= PlaylistSource::kEarlyMinLeadSec && l.rbegin()->second > left);
        const auto a = p.main.starts();   // the main source plays every song
        for (size_t i = 1; i < a.size(); i++) CHECK(a[i].number == a[i - 1].number + 1);
    }
    {   // Previous counts back, and what was sent early stays good
        Pair p(c);
        p.blocks(9);
        const size_t n = p.early.starts().size();
        p.main.previous();
        p.blocks(1);
        CHECK(p.main.songNumber() == 1 && p.main.starts().back().path == c.tracks[0]);
        CHECK(p.early.starts().size() == n);
        p.blocks(11);
        CHECK(p.main.songNumber() == 3 && p.samePcm(3, 5));
    }
    {   // the list is edited: a song the main source will not play under that number is left at once
        Pair p(c);
        p.blocks(2);
        SlotConfig d = c;
        d.tracks.erase(d.tracks.begin() + 2);   // the one being sent early
        p.main.update(d);
        p.blocks(1);
        CHECK(p.early.starts().size() == 2 && p.early.starts().back().path == c.tracks[3] && p.early.starts().back().number == 3);
        d.tracks.push_back(c.tracks[0]);   // an edit further on changes nothing
        p.main.update(d);
        p.blocks(1);
        CHECK(p.early.starts().size() == 2);
    }
    {   // Play once: the early source ends first, quietly; one song over and over works too
        SlotConfig o = c;
        o.repeat = RepeatMode::Once;
        o.tracks.resize(3);
        Pair p(o);
        p.blocks(16);
        CHECK(p.early.starts().size() == 1 && p.main.starts().size() == 3 && p.samePcm(3, 100));
        CHECK(p.main.status().finished && p.early.status().finished);
        SlotConfig one = c;
        one.repeat = RepeatMode::One;
        Pair q(one);
        q.blocks(20);
        CHECK(q.leads().size() >= 2 && q.leads().begin()->second == q.leads().rbegin()->second);
    }
    fs::remove_all(dir);
    if (!fails) printf("ok\n");
    return fails ? 1 : 0;
}
