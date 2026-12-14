// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Echoes as long as the guard interval: two equal paths 2.4 ms apart that fade on their own cost hardly more sound than two 1 ms apart, with the sender's
// clock right or 60 ppm off.
#include "known_signal.h"
#include <cstdio>
using namespace knownsig;

// Part of the superframes lost, in percent.
static double lost(double delayMs, double ppm) {
    const int each = 60, runs = 3, pad = 20000;
    const ProfileId id = widthProfileId(1, 3, SignalVariant::Strong);
    const OfdmConfig oc = ofdmConfigFor(profileWithLevel(id, ProtectionLevel::Strong));
    Generator g;
    station(g, ProtectionLevel::Strong, each, false, 5);
    const auto sent = g.render();
    double power = 0, got = 0;
    for (float v : sent) power += (double)v * v / (double)sent.size();
    std::vector<float> x((size_t)pad, 0.f);
    x.insert(x.end(), sent.begin(), sent.end());
    x.insert(x.end(), (size_t)pad, 0.f);
    for (int run = 0; run < runs; run++) {
        kaalmtest::Rng r((uint64_t)(1000 * run + 17));
        kaalmtest::Watterson w;
        w.fs = oc.fs; w.fading = true; w.dopplerHz = 0.2; w.delayMs = delayMs; w.cfoHz = 7;
        std::vector<float> y = kaalmtest::applyChannel(x, w, 28, OfdmLayout(oc).bandwidthHz(), r, power);
        if (ppm != 0) {   // cubic interpolation
            std::vector<float> z;
            for (double at = 1; at + 3 < (double)y.size(); at += 1 + ppm * 1e-6) {
                const size_t i = (size_t)at;
                const double u = at - (double)i, a = y[i - 1], b = y[i], c = y[i + 1], d = y[i + 2];
                z.push_back((float)(b + 0.5 * u * (c - a + u * (2 * a - 5 * b + 4 * c - d + u * (3 * (b - c) + d - a)))));
            }
            y = std::move(z);
        }
        KaalmReceiver rx(id, (int)oc.fs);
        for (size_t i = 0; i < y.size(); i += 4800) { rx.feed(&y[i], std::min<size_t>(4800, y.size() - i)); rx.takeAudio(); }
        got += (double)rx.status().slots[0].levelOkCount[0];
    }
    return 100 * (1 - got / (each * runs));
}

int main() {
    int failures = 0;
    for (const auto& [ms, ppm] : {std::pair{1.0, 0.0}, {2.4, 0.0}, {2.4, 60.0}, {2.4, -60.0}}) {
        const double v = lost(ms, ppm);
        const bool ok = v < 8;
        printf("%s: echo %.1f ms, clock %+.0f ppm: %.1f %% lost\n", ok ? "ok  " : "FAIL", ms, ppm, v);
        failures += !ok;
    }
    return failures ? 1 : 0;
}
