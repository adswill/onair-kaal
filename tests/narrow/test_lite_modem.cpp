// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KA-NARROW Lite: Far (one rate 0.4 word over a block) and Clear (two rate 19/24 words over a block) overs through AWGN at 12 dB and a carrier offset of
// 70 Hz come back byte for byte with the right speed and an end flag; a receiver that joins in the middle of an over locks on the next sync burst; a
// 2 ms / 1 Hz two-path fade at 14 dB loses at most one Far block of ten; noise alone gives nothing. Fixed seeds.
#include "narrow_test_channel.h"
#include "dect2/narrow/lite.h"
#include <cstdio>
#include <cstring>
using namespace dect2::narrow;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)

static lite::Super mk(std::mt19937& g, int seq, bool end) {
    lite::Super sf; sf.seq = (uint8_t)seq; sf.end = end; sf.msgId = 5; sf.sideIdx = (uint8_t)seq; sf.area.resize(lite::kAreaBytes);
    for (auto& b : sf.area) b = (uint8_t)g();
    for (auto& b : sf.side) b = (uint8_t)g();
    return sf;
}
// An over of 'blocks' blocks; every Super that was sent goes to 'sent'; 'cut' gives the sample index of each block start.
static std::vector<cf> over(std::mt19937& g, bool far, int blocks, std::vector<lite::Super>& sent, std::vector<size_t>* cut = nullptr) {
    lite::Modulator mod;
    auto x = mod.start();
    for (int b = 0; b < blocks; b++) {
        std::vector<lite::Super> sv;
        for (int k = 0; k < (far ? 1 : 2); k++) sv.push_back(mk(g, (int)sent.size() + k, b == blocks - 1 && k == (far ? 0 : 1)));
        if (cut) cut->push_back(x.size());
        const auto y = mod.block(sv);
        x.insert(x.end(), y.begin(), y.end());
        for (auto& s : sv) sent.push_back(s);
    }
    const auto t = mod.finish(); x.insert(x.end(), t.begin(), t.end());
    return x;
}
static std::vector<lite::Event> receive(const std::vector<cf>& y) {
    lite::Receiver rx;
    for (size_t at = 0; at < y.size(); at += 3000) rx.push(&y[at], std::min<size_t>(3000, y.size() - at));
    return rx.take();
}
static void exact(const std::vector<lite::Event>& ev, const std::vector<lite::Super>& sent, bool far, size_t first, const char* what) {
    size_t n = 0; int starts = 0, ends = 0;
    for (const auto& e : ev) {
        if (e.kind == lite::Event::Start) starts++;
        if (e.kind == lite::Event::End) ends++;
        if (e.kind != lite::Event::Frame) continue;
        const size_t i = first + n++;
        CHECK(e.ok && i < sent.size(), "%s: frame %zu lost", what, i);
        if (e.ok && i < sent.size()) CHECK(e.s.area == sent[i].area && e.s.seq == sent[i].seq && e.s.msgId == 5 && e.s.end == sent[i].end && e.far == far && e.s.far == far && !std::memcmp(e.s.side, sent[i].side, lite::kSideBytes), "%s: frame %zu differs", what, i);
    }
    CHECK(starts == 1 && n == sent.size() - first && ends == 1, "%s: starts %d frames %zu ends %d", what, starts, n, ends);
}
int main() {
    std::mt19937 g(9);
    for (int far = 1; far >= 0; far--) {
        std::vector<lite::Super> sent;
        const auto x = over(g, far, far ? 5 : 3, sent);
        const auto y = nt::channel(x, 9000, 24000, 70.0, 12.0, g);
        exact(receive(y), sent, far, 0, far ? "far" : "clear");
    }
    {   // late join: the receiver hears the over from the middle of block 1; the next sync burst (before block 2) locks it
        std::vector<lite::Super> sent; std::vector<size_t> cut;
        const auto x = over(g, true, 6, sent, &cut);
        const std::vector<cf> part(x.begin() + (long)(cut[1] + lite::kBlockSamples / 2), x.end());
        const auto y = nt::channel(part, 9000, 24000, -40.0, 12.0, g);
        const auto ev = receive(y);
        int ok = 0, first = -1;
        for (const auto& e : ev) if (e.kind == lite::Event::Frame && e.ok) { if (first < 0) first = e.s.seq; ok++; }
        CHECK(ok == 4 && first == 2, "late join: %d frames, first seq %d", ok, first);
    }
    {   // fading
        int ok = 0, all = 0;
        for (int o = 0; o < 3; o++) {
            std::vector<lite::Super> sent;
            const auto x = over(g, true, 4, sent);
            const auto f = nt::watterson(x, 2.0, 1.0, g);
            const auto y = nt::channel(f, 9000, 24000, 20.0, 14.0, g);
            all += (int)sent.size();
            for (const auto& e : receive(y)) if (e.kind == lite::Event::Frame && e.ok) ok++;
        }
        CHECK(ok >= all - 1, "fading: %d of %d", ok, all);
    }
    std::vector<cf> noise(96000);
    std::normal_distribution<float> nd(0.f, 0.3f);
    for (auto& v : noise) v = cf(nd(g), nd(g));
    lite::Receiver rn; rn.push(noise.data(), noise.size());
    CHECK(rn.take().empty() && !rn.locked(), "noise alone gave an event");
    std::printf(fails ? "FAILED\n" : "ok\n");
    return fails ? 1 : 0;
}
