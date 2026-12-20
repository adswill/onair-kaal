// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KASA: (1) Balanced (two narrow frames per burst) follows a Doppler offset and drift; (2) the tracker loses the tone when the signal drops out
// and finds it again on a later burst that sits 15 kHz away.
#include "dect2/kasa/kasa.h"
#include <cmath>
#include <cstdio>
#include <random>
using namespace dect2::kasa;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)
static const double kPi = 3.14159265358979;
static double sigmaFor(const std::vector<cf>& b, double snrDb) {   // noise per component for this SNR in 2500 Hz
    double e = 0; for (auto& v : b) e += std::norm(v);
    return std::sqrt(e / b.size() * 48000.0 / 2500.0 / std::pow(10.0, snrDb / 10) / 2);
}
// puts burst b at sample 'at' of y with a Doppler line off0 + rate * t (t from the start of y)
static void place(std::vector<cf>& y, const std::vector<cf>& b, size_t at, double off0, double rate, double cutFrom = -1, double cutTo = -1) {
    for (size_t i = 0; i < b.size() && at + i < y.size(); i++) {
        const size_t k = at + i; const double t = (double)k / 48000.0;
        const double ph = 2 * kPi * (off0 * t + 0.5 * rate * t * t);
        cf s = b[i];
        const double tb = (double)i / 48000.0;
        if (cutFrom >= 0 && tb >= cutFrom && tb < cutTo) s = cf(0, 0);
        y[k] += s * cf((float)std::cos(ph), (float)std::sin(ph));
    }
}
static void feed(Receiver& rx, const std::vector<cf>& y) { for (size_t at = 0; at < y.size(); at += 4096) rx.push(&y[at], std::min<size_t>(4096, y.size() - at)); }
int main() {
    // 1. Balanced with Doppler
    {
        Sender tx(Profile::Balanced); tx.setCallsign("LY1KA"); tx.setChannel(0, 3.9f);
        const auto b = tx.nextBurst();
        std::vector<cf> y(48000 + b.size() + 24000);
        place(y, b, 48000, 8000, 150);
        const double sg = sigmaFor(b, 2.0); std::mt19937 g(3); std::normal_distribution<float> nd(0.f, (float)sg);
        for (auto& v : y) v += cf(nd(g), nd(g));
        Receiver rx; feed(rx, y);
        const View v = rx.view();
        std::printf("balanced: packets %d callsign %s\n", v.packets, v.callsign.c_str());
        CHECK(v.packets == 1 && v.callsign == "LY1KA" && v.tm.size() == 1, "balanced burst decoded: %d packets", v.packets);
    }
    // 2. drop-out and re-lock
    {
        Sender tx(Profile::Fast); tx.setCallsign("LY1KA"); tx.setChannel(0, 3.9f);
        const auto b1 = tx.nextBurst(), b2 = tx.nextBurst(), b3 = tx.nextBurst();
        const size_t gap = 3 * 48000;
        std::vector<cf> y(48000 + b1.size() + gap + b2.size() + gap + b3.size() + 24000);
        const size_t a1 = 48000, a2 = a1 + b1.size() + gap, a3 = a2 + b2.size() + gap;
        place(y, b1, a1, 8000, 0);
        place(y, b2, a2, 8000, 0, 0.9, 1.6);          // the signal drops out for 0.7 s in the middle of the burst
        place(y, b3, a3, -7000, 0);                  // and the next one is 15 kHz away
        const double sg = sigmaFor(b1, 6.0); std::mt19937 g(4); std::normal_distribution<float> nd(0.f, (float)sg);
        for (auto& v : y) v += cf(nd(g), nd(g));
        Receiver rx; int gapN = 0, gapLocked = 0; bool lockedIn1 = false, lockedIn3 = false; double off3 = 0;
        for (size_t at = 0; at < y.size(); at += 4096) {
            rx.push(&y[at], std::min<size_t>(4096, y.size() - at));
            const size_t e = at + 4096;
            if (e > a1 + 24000 && e < a1 + 40000 && rx.locked()) lockedIn1 = true;
            if (e > a2 + b2.size() + 48000 && e < a3 - 24000) { gapN++; if (rx.locked()) gapLocked++; }
            if (e > a3 + 24000 && e < a3 + 40000 && rx.locked()) { lockedIn3 = true; off3 = rx.offsetHz(); }
        }
        const View v = rx.view();
        std::printf("relock: packets %d, locked in 1: %d, in gap: %d of %d blocks, in 3: %d (offset %.0f)\n", v.packets, lockedIn1, gapLocked, gapN, lockedIn3, off3);
        CHECK(lockedIn1, "locked on the first burst");
        CHECK(gapN > 10 && gapLocked * 10 < gapN, "let go of the tone in the quiet gap");
        CHECK(lockedIn3 && std::fabs(off3 + 7000) < 100, "found the third burst again at -7 kHz (offset %.0f)", off3);
        CHECK(v.packets >= 2, "first and third bursts decoded (%d packets)", v.packets);
    }
    std::printf(fails ? "kasa relock: FAILED\n" : "kasa relock: ok\n");
    return fails ? 1 : 0;
}
