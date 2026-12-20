// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KA-NARROW Lite: an over (preamble, training symbol, superframes with an end flag) through AWGN at 12 dB and a carrier offset of 70 Hz is found, every
// superframe comes back byte for byte, the end flag ends the over; noise alone gives nothing. Fixed seed.
#include "narrow_test_channel.h"
#include "dect2/narrow/lite.h"
#include <cstdio>
#include <cstring>
using namespace dect2::narrow;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)
int main() {
    std::mt19937 g(9);
    lite::Modulator mod;
    auto x = mod.start();
    std::vector<lite::Super> sent;
    for (int s = 0; s < 3; s++) {
        lite::Super sf; sf.seq = (uint8_t)s; sf.end = s == 2; sf.msgId = 5; sf.sideIdx = (uint8_t)s; sf.area.resize(lite::kAreaBytes);
        for (auto& b : sf.area) b = (uint8_t)g();
        for (auto& b : sf.side) b = (uint8_t)g();
        const auto y = mod.super(sf);
        CHECK((int)y.size() == lite::kSuperSamples, "superframe length %zu", y.size());
        x.insert(x.end(), y.begin(), y.end()); sent.push_back(sf);
    }
    const auto t = mod.finish(); x.insert(x.end(), t.begin(), t.end());
    const auto y = nt::channel(x, 9000, 24000, 70.0, 12.0, g);
    lite::Receiver rx;
    for (size_t at = 0; at < y.size(); at += 3000) rx.push(&y[at], std::min<size_t>(3000, y.size() - at));
    int frames = 0, starts = 0, ends = 0;
    for (const auto& e : rx.take()) {
        if (e.kind == lite::Event::Start) { starts++; CHECK(std::fabs(e.offsetHz - 70.0) < 8, "offset %.1f", e.offsetHz); }
        if (e.kind == lite::Event::End) ends++;
        if (e.kind == lite::Event::Frame) {
            CHECK(e.ok, "superframe %d lost", frames);
            if (e.ok && frames < 3) { CHECK(e.s.area == sent[(size_t)frames].area && e.s.seq == frames && e.s.msgId == 5 && !std::memcmp(e.s.side, sent[(size_t)frames].side, lite::kSideBytes), "superframe %d differs", frames); CHECK(std::fabs(e.snrDb - 12.0) < 3.0, "snr estimate %.1f", e.snrDb); }
            frames++;
        }
    }
    CHECK(starts == 1 && frames == 3 && ends == 1, "starts %d frames %d ends %d", starts, frames, ends);
    std::vector<cf> noise(96000);
    std::normal_distribution<float> nd(0.f, 0.3f);
    for (auto& v : noise) v = cf(nd(g), nd(g));
    lite::Receiver rn; rn.push(noise.data(), noise.size());
    CHECK(rn.take().empty() && !rn.locked(), "noise alone gave an event");
    std::printf(fails ? "FAILED\n" : "ok\n");
    return fails ? 1 : 0;
}
