// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KAMS in the app's receiver: three messages (one per speed, one with a callsign) at three audio offsets go into AutoReceiver in mode 8 at 48 kHz and at 240 kHz,
// with and without its own thread; the same text and callsign come out once each. Automatic mode does not look for KAMS.
#include "auto_rx.h"
#include "dect2/narrow/textpack.h"
#include <cmath>
#include <cstdio>
#include <random>
using namespace kaalapp;
namespace nr = dect2::narrow;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)

static std::vector<dect2::cf32> signal48() {
    std::vector<dect2::cf32> x(48000 * 15);
    auto put = [&](nr::Profile p, double off, double at, const std::string& wire) {
        const auto s = nr::modulateText(p, wire);
        const size_t a0 = (size_t)(at * 48000);
        for (size_t i = 0; i < s.size() && a0 + i < x.size(); i++) {
            const double ph = 2 * 3.14159265358979 * off * (double)(a0 + i) / 48000.0;
            x[a0 + i] += 0.25f * s[i] * dect2::cf32((float)std::cos(ph), (float)std::sin(ph));
        }
    };
    put(nr::Profile::Fast, 700, 1.0, kamsWire("LY1KA", "CQ CQ de LY1KA test"));
    put(nr::Profile::Balanced, -500, 3.0, kamsWire("", "hello from balanced"));
    put(nr::Profile::Ultra, 213, 6.0, kamsWire("DL1ABC", "CQ DE DL1ABC K"));
    std::mt19937 g(5); std::normal_distribution<float> nd(0.f, 0.004f);
    for (auto& v : x) v += dect2::cf32(nd(g), nd(g));
    return x;
}
static std::vector<dect2::cf32> upsample(const std::vector<dect2::cf32>& x, int k) {
    std::vector<dect2::cf32> y(x.size() * (size_t)k);
    for (size_t i = 0; i < y.size(); i++) { const size_t j = i / (size_t)k; const float u = (float)(i % (size_t)k) / (float)k; y[i] = x[j] * (1 - u) + x[std::min(j + 1, x.size() - 1)] * u; }
    return y;
}
static AutoView hear(const std::vector<dect2::cf32>& x, double rate, int mode, bool async, double centre = 0) {
    AutoReceiver rx;
    rx.setSilent(true);
    rx.setMode(mode);
    rx.setKamsCentre(centre);
    rx.setAsync(async);
    rx.configure(rate);
    for (size_t at = 0; at < x.size(); at += 4096) {
        rx.feed(&x[at], std::min<size_t>(4096, x.size() - at));
        if (async && (at / 4096) % 12 == 11) rx.flush();   // a live input arrives in real time: keep the thread from being 20 s behind
    }
    const std::vector<dect2::cf32> z((size_t)rate);
    rx.feed(z.data(), z.size());
    rx.flush();
    rx.feed(z.data(), (size_t)(rate * 0.3));
    return rx.view();
}
static void check(const AutoView& v, const char* what) {
    CHECK(v.kams.count() == 3, "%s: %zu messages", what, v.kams.count());
    if (v.kams.count() != 3) return;
    int ok = 0;
    for (const KamsMsg& m : *v.kams.msgs) {
        if (m.speed == 2 && m.call == "LY1KA" && m.text == "CQ CQ de LY1KA test" && std::fabs(m.freqHz - 700) < 40) ok++;
        else if (m.speed == 1 && m.call.empty() && m.text == "hello from balanced" && std::fabs(m.freqHz + 500) < 40) ok++;
        else if (m.speed == 0 && m.call == "DL1ABC" && m.text == "CQ DE DL1ABC K" && std::fabs(m.freqHz - 213) < 40) ok++;
        else CHECK(false, "%s: unexpected message speed %d '%s' '%s' at %.0f Hz", what, m.speed, m.call.c_str(), m.text.c_str(), m.freqHz);
    }
    CHECK(ok == 3, "%s: %d of 3 right", what, ok);
}
int main() {
    const std::vector<dect2::cf32> x = signal48(), y = upsample(x, 5);
    check(hear(x, 48000, 8, false), "48 kHz");
    check(hear(y, 240000, 8, true), "240 kHz");
    const std::vector<dect2::cf32> head(x.begin(), x.begin() + 48000 * 5);
    CHECK(hear(head, 48000, 0, false).kams.count() == 0, "automatic mode listened for KAMS");
    {   // a signal 12 kHz from the middle: heard only when the search is centred there
        std::vector<dect2::cf32> z(48000 * 6);
        const auto s = nr::modulateText(nr::Profile::Balanced, kamsWire("LY1KA", "far away"));
        for (size_t i = 0; i < s.size() && 24000 + i < z.size(); i++) { const double ph = 2 * 3.14159265358979 * 12000.0 * (double)(24000 + i) / 48000.0; z[24000 + i] = 0.25f * s[i] * dect2::cf32((float)std::cos(ph), (float)std::sin(ph)); }
        CHECK(hear(z, 48000, 8, false, 0).kams.count() == 0, "heard a signal 12 kHz away from the middle");
        const AutoView v = hear(z, 48000, 8, false, 12000);
        CHECK(v.kams.count() == 1 && v.kams.msgs->at(0).text == "far away" && std::fabs(v.kams.msgs->at(0).freqHz - 12000) < 40, "centred search: %zu messages", v.kams.count());
    }
    std::printf(fails ? "FAILED\n" : "ok\n");
    return fails ? 1 : 0;
}
