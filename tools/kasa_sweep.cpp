// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KASA: finds the SNR (in 2500 Hz) where a burst loses 1 % of its packets with a Doppler offset (up to +-8 kHz) and drift (up to +-200 Hz/s).
// Usage: kasa_sweep [trials]   (each trial: 1.5 s of noise, one burst, 0.5 s of noise; a loss is anything but exactly the packet that was sent)
#include "dect2/kasa/kasa.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
using namespace dect2::kasa;
static double lossAt(Profile p, double snr, int trials, unsigned seed) {
    std::mt19937 g(seed);
    int bad = 0;
    for (int t = 0; t < trials; t++) {
        Sender tx(p); tx.setCallsign("LY1KA"); tx.setChannel(0, 3.9f); tx.setChannel(3, 21.5f);
        const auto b = tx.nextBurst();
        double e = 0; for (auto& v : b) e += std::norm(v);
        const double sg = std::sqrt(e / b.size() * 48000.0 / 2500.0 / std::pow(10.0, snr / 10) / 2);
        std::normal_distribution<float> nd(0.f, (float)sg);
        const double off = ((double)(g() % 2001) - 1000.0) / 1000.0 * 8000.0, rate = ((double)(g() % 2001) - 1000.0) / 1000.0 * 200.0;
        const size_t lead = 72000, tail = 24000;
        std::vector<cf> y(lead + b.size() + tail);
        for (size_t i = 0; i < y.size(); i++) {
            const double tt = (double)i / 48000.0, ph = 2 * 3.14159265358979 * (off * tt + 0.5 * rate * tt * tt);
            const cf s = i >= lead && i - lead < b.size() ? b[i - lead] : cf(0, 0);
            y[i] = s * cf((float)std::cos(ph), (float)std::sin(ph)) + cf(nd(g), nd(g));
        }
        Receiver rx;
        for (size_t at = 0; at < y.size(); at += 4096) rx.push(&y[at], std::min<size_t>(4096, y.size() - at));
        const View v = rx.view();
        if (!(v.packets == 1 && v.callsign == "LY1KA" && v.tm.size() == 2)) bad++;
    }
    return (double)bad / trials;
}
int main(int argc, char** argv) {
    const int trials = argc > 1 ? std::atoi(argv[1]) : 100;
    const Profile ps[2] = {Profile::Balanced, Profile::Fast};
    const double hi[2] = {10, 20};
    for (int k = 0; k < 2; k++) {
        double thr = 1e9;
        for (double s = hi[k]; s >= -20; s -= 1.0) {
            const double l = lossAt(ps[k], s, trials, 100 + (unsigned)k);
            std::printf("%s snr %.0f loss %.0f%%\n", dect2::narrow::params(ps[k]).name, s, l * 100);
            std::fflush(stdout);
            if (l <= 0.01) thr = s; else break;
        }
        std::printf("=> %s 1%% loss at %.0f dB (2500 Hz)\n", dect2::narrow::params(ps[k]).name, thr);
    }
}
