// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KAAL-Lite push to talk: LiteTx (idle = exact zeros; PTT on = a signal that LiteLane decodes with the voice and the callsign; PTT off = the end
// marker, then zeros again) and a typed text burst while idle.
#include "lite_lane.h"
#include "lite_tx.h"
#include <cmath>
#include <cstdio>
using namespace kaalapp;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)

static std::vector<float> voice(size_t n) {   // a voiced vowel-like sound, 48 kHz
    std::vector<float> v(n);
    for (size_t i = 0; i < n; i++) {
        const double t = (double)i / 48000, f0 = 120 + 20 * std::sin(2 * M_PI * 2 * t);
        double s = 0;
        for (int h = 1; h < 25; h++) s += std::sin(2 * M_PI * f0 * h * t) / h * (1.0 + 2.0 * std::exp(-std::pow((f0 * h - 700) / 200, 2)) + 1.5 * std::exp(-std::pow((f0 * h - 1200) / 250, 2)));
        v[i] = (float)(0.25 * s * (0.6 + 0.4 * std::sin(2 * M_PI * 3 * t)));
    }
    return v;
}
static bool allZero(const std::vector<std::complex<float>>& x, size_t a, size_t b) { for (size_t i = a; i < b && i < x.size(); i++) if (x[i] != std::complex<float>(0, 0)) return false; return true; }

int main() {
    LiteTx tx(true);
    tx.setCallsign("KAAL1");
    const size_t step = 4800;
    std::vector<std::complex<float>> all;
    auto run = [&](double sec, bool ptt, const std::vector<float>* mic, size_t& at) {
        tx.setPtt(ptt);
        for (size_t s = 0; s < (size_t)(sec * 48000); s += step) {
            const auto y = tx.step(step, mic ? mic->data() + at : nullptr);
            all.insert(all.end(), y.begin(), y.end());
            at += step;
        }
    };
    const std::vector<float> mic = voice(48000 * 12);
    size_t at = 0;
    run(3, false, nullptr, at);
    const size_t idleEnd = all.size();
    CHECK(allZero(all, 0, idleEnd), "idle is not zeros");
    CHECK(!tx.inOver(), "idle reports an over");
    at = 0;
    run(8, true, &mic, at);
    CHECK(tx.inOver(), "PTT held but no signal");
    const size_t held = all.size();
    run(8, false, nullptr, at);
    // the signal ended: zeros at the end of the tail
    CHECK(!tx.inOver(), "still in an over 8 s after release");
    CHECK(allZero(all, all.size() - 48000, all.size()), "not zeros after the end marker");
    double pk = 0; size_t nz = 0;
    for (size_t i = idleEnd; i < all.size(); i++) { pk = std::max(pk, (double)std::abs(all[i])); if (all[i] != std::complex<float>(0, 0)) nz++; }
    std::printf("peak %.3f, signal %.1f s\n", pk, nz / 48000.0);
    CHECK(pk > 0.05 && pk < 1.0, "peak %.3f", pk);
    CHECK(nz > 8 * 48000 && held > idleEnd, "signal length %.1f s", nz / 48000.0);

    LiteLane lane;
    lane.configure(48000);
    lane.keepVoice(true);
    lane.setPlay(0.5f, true, true, nullptr);
    uint32_t r = 12345;
    for (size_t o = 0; o < all.size(); o += 4096) {
        std::vector<std::complex<float>> b(all.begin() + (long)o, all.begin() + (long)std::min(all.size(), o + 4096));
        for (auto& v : b) { r = r * 1664525u + 1013904223u; const float a = ((r >> 8) / 16777216.f - 0.5f) * 0.001f; v += std::complex<float>(a, -a); }
        lane.feed(b.data(), b.size());
    }
    const LiteView v = lane.view();
    std::printf("heard: on %d speed %s callsign '%s' overs %d snr %.0f\n", v.on, v.speed.c_str(), v.callsign.c_str(), v.overs, (double)v.snrDb);
    CHECK(v.on && v.speed == "Far" && v.callsign == "KAAL1" && v.overs == 1 && !v.receiving, "the over was not heard");
    const std::vector<int16_t> pcm = lane.takeVoice();
    double e = 0; for (int16_t x : pcm) e += (double)x * x;
    CHECK(pcm.size() >= 8 * 8000 && std::sqrt(e / pcm.size()) > 300, "voice %zu samples, rms %.0f", pcm.size(), pcm.empty() ? 0.0 : std::sqrt(e / pcm.size()));

    // a text typed while idle goes as a burst, and the tail is zeros again
    LiteTx t2(true);
    t2.setCallsign("KAAL2");
    t2.sendText("Hello from the burst.");
    std::vector<std::complex<float>> b2;
    for (int i = 0; i < 40; i++) { const auto y = t2.step(step, nullptr); b2.insert(b2.end(), y.begin(), y.end()); }
    CHECK(!allZero(b2, 0, b2.size()) && allZero(b2, b2.size() - 24000, b2.size()), "text burst shape");
    LiteLane l2;
    l2.configure(48000);
    l2.setPlay(0.5f, true, true, nullptr);
    b2.resize(b2.size() + 48000);
    for (size_t o = 0; o < b2.size(); o += 4096) l2.feed(&b2[o], std::min<size_t>(4096, b2.size() - o));
    const LiteView w = l2.view();
    CHECK(w.callsign == "KAAL2" && w.text == "Hello from the burst.", "burst text '%s' '%s'", w.callsign.c_str(), w.text.c_str());
    if (fails) { std::printf("%d FAILED\n", fails); return 1; }
    std::printf("all good\n");
    return 0;
}
