// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KA-NARROW Lite 2 (streaming, 160 ms frames): Far and Clear overs through AWGN at 8 / 12 dB and a carrier offset of 70 Hz come back byte for byte with the
// right speed and an end flag; a receiver that joins in the middle of an over locks on the next sync pair; two-path fading (Far 2 ms / 1 Hz at 20 dB, Clear
// 1 ms / 1 Hz at 28 dB) loses a few frames at most (the channel estimate must follow a fade of either path); noise alone gives nothing. Fixed seeds.
// The sweep of all speeds and channels is the tool lite_sweep.
#include "narrow_test_channel.h"
#include "dect2/narrow/lite.h"
#include <cstdio>
#include <cstring>
using namespace dect2::narrow;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)

static std::vector<cf> over(std::mt19937& g, bool far, int frames, std::vector<lite::Frame>& sent, std::vector<size_t>* cut = nullptr) {
    lite::Modulator mod;
    auto x = mod.start(far);
    for (int i = 0; i < frames; i++) {
        lite::Frame f; f.far = far; f.seq = (uint8_t)i; f.side = (uint8_t)(i * 7); f.end = i == frames - 1;
        f.data.resize(far ? lite::kFarData : lite::kClearData);
        for (auto& v : f.data) v = (uint8_t)g();
        sent.push_back(f);
        if (cut) cut->push_back(x.size());
        const auto y = mod.frame(f); x.insert(x.end(), y.begin(), y.end());
    }
    const auto t = mod.finish(); x.insert(x.end(), t.begin(), t.end());
    return x;
}
static std::vector<lite::Event> receive(const std::vector<cf>& y) {
    lite::Receiver rx;
    for (size_t at = 0; at < y.size(); at += 3000) rx.push(&y[at], std::min<size_t>(3000, y.size() - at));
    return rx.take();
}
int main() {
    std::mt19937 g(9);
    for (int far = 1; far >= 0; far--) {
        std::vector<lite::Frame> sent;
        const auto y = nt::channel(over(g, far, 20, sent), 9000, 24000, 70.0, far ? 8.0 : 12.0, g);
        size_t n = 0; int starts = 0, ends = 0;
        for (const auto& e : receive(y)) {
            if (e.kind == lite::Event::Start) starts++;
            if (e.kind == lite::Event::End) ends++;
            if (e.kind != lite::Event::Frame) continue;
            const size_t i = n++;
            CHECK(e.ok && i < sent.size(), "%s: frame %zu lost", far ? "far" : "clear", i);
            if (e.ok && i < sent.size()) CHECK(e.f.data == sent[i].data && e.f.seq == sent[i].seq && e.f.side == sent[i].side && e.f.end == sent[i].end && e.far == (bool)far, "frame %zu differs", i);
        }
        CHECK(starts == 1 && n == sent.size() && ends == 1, "starts %d frames %zu ends %d", starts, n, ends);
    }
    {   // late join: the receiver hears the over from the middle of frame 8; the sync pair before frame 12 locks it
        std::vector<lite::Frame> sent; std::vector<size_t> cut;
        const auto x = over(g, true, 24, sent, &cut);
        const std::vector<cf> part(x.begin() + (long)cut[8] + 3 * lite::kSymbolSamples48 * 2 / 2, x.end());
        const auto ev = receive(nt::channel(part, 9000, 24000, -40.0, 12.0, g));
        int ok = 0, first = -1;
        for (const auto& e : ev) if (e.kind == lite::Event::Frame && e.ok) { if (first < 0) first = e.f.seq; ok++; }
        CHECK(ok == 12 && first == 12, "late join: %d frames, first seq %d", ok, first);
    }
    for (int far = 1; far >= 0; far--) {   // fading: Far 2 ms / 1 Hz at 20 dB, Clear 1 ms / 1 Hz at 28 dB
        int ok = 0, all = 0;
        for (int o = 0; o < 3; o++) {
            std::vector<lite::Frame> sent;
            const auto x = over(g, far, 20, sent);
            const auto y = nt::channel(nt::watterson(x, far ? 2.0 : 1.0, 1.0, g), 9000, 24000, 20.0, far ? 20.0 : 28.0, g);
            all += (int)sent.size();
            for (const auto& e : receive(y)) if (e.kind == lite::Event::Frame && e.ok) ok++;
        }
        CHECK(ok >= all - 4, "%s fading: %d of %d", far ? "far" : "clear", ok, all);
    }
    std::vector<cf> noise(96000);
    std::normal_distribution<float> nd(0.f, 0.3f);
    for (auto& v : noise) v = cf(nd(g), nd(g));
    lite::Receiver rn; rn.push(noise.data(), noise.size());
    CHECK(rn.take().empty() && !rn.locked(), "noise alone gave an event");
    std::printf(fails ? "FAILED\n" : "ok\n");
    return fails ? 1 : 0;
}
