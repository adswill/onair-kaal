// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KASA: a burst with a Doppler offset up to 10 kHz and a drift up to 200 Hz/s is received (Fast, 6 dB in 2.5 kHz), and the offset and drift are measured.
#include "dect2/kasa/kasa.h"
#include <cmath>
#include <cstdio>
#include <random>
using namespace dect2::kasa;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)
int main() {
    struct C { double off, rate; } cases[] = {{0, 0}, {8000, 200}, {-9500, -200}};
    for (const C& c : cases) {
        Sender tx(Profile::Fast); tx.setCallsign("LY1KA"); tx.setChannel(0, 3.9f);
        const auto b = tx.nextBurst();
        const size_t lead = 48000, tail = 24000;
        std::vector<cf> y(lead + b.size() + tail);
        double e = 0; for (auto& v : b) e += std::norm(v);
        const double sigma = std::sqrt(e / b.size() * 48000.0 / 2500.0 / std::pow(10.0, 0.6) / 2);
        std::mt19937 g(11); std::normal_distribution<float> nd(0.f, (float)sigma);
        for (size_t i = 0; i < y.size(); i++) {
            const double t = (double)i / 48000.0, ph = 2 * 3.14159265358979 * (c.off * t + 0.5 * c.rate * t * t);
            const cf s = i >= lead && i - lead < b.size() ? b[i - lead] : cf(0, 0);
            y[i] = s * cf((float)std::cos(ph), (float)std::sin(ph)) + cf(nd(g), nd(g));
        }
        Receiver rx; double offAt = 0, driftAt = 0, atT = 0;
        for (size_t at = 0; at < y.size(); at += 4096) {
            rx.push(&y[at], std::min<size_t>(4096, y.size() - at));
            if (rx.locked() && at > lead + 30000 && at < lead + 50000) { offAt = rx.offsetHz(); driftAt = rx.driftHzPerSec(); atT = (double)(at + 4096) / 48000.0; }
        }
        const View v = rx.view();
        std::printf("offset %+.0f Hz drift %+.0f Hz/s: packets %d, tracked offset %.0f drift %.0f\n", c.off, c.rate, v.packets, offAt, driftAt);
        CHECK(v.packets == 1 && v.callsign == "LY1KA" && v.tm.size() == 1, "burst decoded: %d packets", v.packets);
        CHECK(std::fabs(driftAt - c.rate) < 80 && std::fabs(offAt - (c.off + c.rate * atT)) < 120, "offset and drift measured (truth offset %.0f)", c.off + c.rate * atT);
    }
    std::printf(fails ? "kasa doppler: FAILED\n" : "kasa doppler: ok\n");
    return fails ? 1 : 0;
}
