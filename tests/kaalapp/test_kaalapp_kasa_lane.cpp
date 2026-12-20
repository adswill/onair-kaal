// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KasaLane (the app's KASA receiver): a burst fed in odd block sizes, at 48 kHz and at 96 kHz, with a Doppler offset, gives the callsign and the
// telemetry; the lane holds what it heard and forgets it on clear().
#include "kasa_lane.h"
#include <cmath>
#include <cstdio>
#include <random>
using namespace kaalapp;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)
static std::vector<dect2::cf32> signal48(double offHz) {
    dect2::kasa::Sender tx(dect2::kasa::Profile::Fast);
    tx.setCallsign("LY1KA"); tx.setChannel(0, 3.9f); tx.setChannel(5, 1200.f);
    const auto b = tx.nextBurst();
    std::vector<dect2::cf32> y(24000, dect2::cf32(0, 0));
    const size_t at = y.size();
    y.resize(at + b.size() + 48000, dect2::cf32(0, 0));
    for (size_t i = 0; i < b.size(); i++) {
        const double ph = 6.283185307179586 * offHz * (double)(at + i) / 48000.0;
        y[at + i] = b[i] * dect2::cf32((float)std::cos(ph), (float)std::sin(ph));
    }
    std::mt19937 g(5); std::normal_distribution<float> nd(0.f, 0.05f);   // a quiet noise floor, as on air
    for (auto& v : y) v += dect2::cf32(nd(g), nd(g));
    return y;
}
static void run(double rate, bool async) {
    const auto y = signal48(7000);
    std::vector<dect2::cf32> x;
    if (rate == 48000) x = y;
    else for (size_t i = 0; i < y.size(); i++) { x.push_back(y[i]); x.push_back(y[i]); }   // 96 kHz: repeated samples, the image is far away
    KasaLane l; l.configure(rate); l.setAsync(async);
    CHECK(!l.view().on, "silent before anything is fed");
    for (size_t at = 0; at < x.size(); at += 3001) l.feed(x.data() + at, std::min<size_t>(3001, x.size() - at));
    l.flush();
    KasaView v = l.view();
    std::printf("rate %.0f async %d: on %d packets %d call %s tm %zu\n", rate, (int)async, v.on, v.v.packets, v.v.callsign.c_str(), v.v.tm.size());
    CHECK(v.on && v.v.packets == 1 && v.v.callsign == "LY1KA" && v.v.tm.size() == 2, "burst decoded at %.0f Hz (async %d)", rate, (int)async);
    l.clear();
    v = l.view();
    CHECK(!v.on && v.v.packets == 0, "clear() forgets");
    l.setAsync(false);
}
int main() {
    run(48000, false);
    run(48000, true);
    run(96000, false);
    std::printf(fails ? "kasa lane: FAILED\n" : "kasa lane: ok\n");
    return fails ? 1 : 0;
}
