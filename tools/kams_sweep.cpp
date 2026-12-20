// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KA-NARROW: finds the SNR (in 2500 Hz) where a profile loses 1 % of its messages. Usage: kams_sweep [fading] [trials]
#include "../tests/narrow/narrow_test_channel.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
using namespace dect2::narrow;
static double lossAt(Profile p, double snr, int trials, bool fade, unsigned seed) {
    const char* m = "CQ CQ de LY1KA KAMS test";
    const std::vector<uint8_t> d(m, m + std::strlen(m));
    const auto sig = modulate(p, d);
    std::mt19937 g(seed);
    int bad = 0;
    for (int t = 0; t < trials; t++) {
        auto s = sig;
        if (fade) s = nt::watterson(s, 2.0, 1.0, g);
        const auto y = nt::channel(s, 12000, 12000, (double)((int)(g() % 2000) - 1000) * 0.05 * params(p).searchHz / 50.0, snr, g);
        Receiver rx;
        for (size_t at = 0; at < y.size(); at += 4096) rx.push(&y[at], std::min<size_t>(4096, y.size() - at));
        const auto o = rx.take();
        if (!(o.size() == 1 && o[0].data == d)) bad++;
    }
    return (double)bad / trials;
}
int main(int argc, char** argv) {
    const bool fade = argc > 1 && !std::strcmp(argv[1], "fading");
    const int trials = argc > 2 ? std::atoi(argv[2]) : 100;
    const double lo[3] = {-26, -16, -6}, hi[3] = {-12, -2, 8};
    const double flo[3] = {-16, -2, 8}, fhi[3] = {-6, 16, 30};   // fading needs more headroom (no diversity: a Rayleigh fade has to be coded through)
    for (int p = 0; p < 3; p++) {
        double thr = 1e9;
        for (double s = fade ? fhi[p] : hi[p]; s >= (fade ? flo[p] : lo[p]) - 1e-9; s -= 1.0) {
            const double l = lossAt((Profile)p, s, trials, fade, 100 + (unsigned)p);
            std::printf("%s %s snr %.0f loss %.0f%%\n", params((Profile)p).name, fade ? "fading" : "awgn", s, l * 100);
            std::fflush(stdout);
            if (l <= 0.01) thr = s; else break;
        }
        std::printf("=> %s 1%% loss at %.0f dB (2500 Hz)\n", params((Profile)p).name, thr);
    }
}
