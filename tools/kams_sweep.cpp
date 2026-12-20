// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KA-NARROW: finds the SNR (in 2500 Hz) where a profile loses 1 % of its messages.
// Usage: kams_sweep [awgn|fading] [trials] [profile 0|1|2|all] [message] [lo hi]   (lo, hi: the SNR range to scan, dB, in 1 dB steps)
#include "../tests/narrow/narrow_test_channel.h"
#include "dect2/narrow/textpack.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
using namespace dect2::narrow;
static double lossAt(Profile p, double snr, int trials, bool fade, unsigned seed, const std::vector<uint8_t>& d) {
    const auto sig = modulate(p, d);
    std::mt19937 g(seed);
    int bad = 0;
    for (int t = 0; t < trials; t++) {
        auto s = sig;
        if (fade) s = nt::watterson(s, 2.0, 1.0, g);
        const auto y = nt::channel(s, 12000, 12000, ((double)(g() % 2001) - 1000.0) / 1000.0 * 0.8 * params(p).searchHz, snr, g);
        Receiver rx;
        for (size_t at = 0; at < y.size(); at += 4096) rx.push(&y[at], std::min<size_t>(4096, y.size() - at));
        const auto o = rx.take();
        if (!(o.size() == 1 && o[0].data == d)) { bad++; if (std::getenv("KAMS_VERBOSE")) std::fprintf(stderr, "  lost trial %d: %zu messages\n", t, o.size()); }
    }
    return (double)bad / trials;
}
int main(int argc, char** argv) {
    const bool fade = argc > 1 && !std::strcmp(argv[1], "fading");
    const int trials = argc > 2 ? std::atoi(argv[2]) : 100;
    const int only = argc > 3 && std::strcmp(argv[3], "all") ? std::atoi(argv[3]) : -1;
    const char* m = argc > 4 ? argv[4] : "CQ CQ de LY1KA KAMS test";
    std::vector<uint8_t> d(m, m + std::strlen(m));
    if (m[0] == '@') d = dect2::narrow::packText(m + 1);   // "@text": the text packed (textpack.h)
    const double lo[3] = {-26, -16, -6}, hi[3] = {-12, -2, 8};
    const double flo[3] = {-16, -2, 8}, fhi[3] = {-6, 16, 30};   // fading needs more headroom (no diversity: a Rayleigh fade has to be coded through)
    for (int p = 0; p < 3; p++) {
        if (only >= 0 && p != only) continue;
        const double l0 = argc > 6 ? std::atof(argv[5]) : fade ? flo[p] : lo[p], h0 = argc > 6 ? std::atof(argv[6]) : fade ? fhi[p] : hi[p];
        double thr = 1e9;
        for (double s = h0; s >= l0 - 1e-9; s -= 1.0) {
            const double l = lossAt((Profile)p, s, trials, fade, 100 + (unsigned)p, d);
            std::printf("%s %s snr %.0f loss %.0f%%\n", params((Profile)p).name, fade ? "fading" : "awgn", s, l * 100);
            std::fflush(stdout);
            if (l <= 0.01) thr = s; else if (!std::getenv("KAMS_FULL")) break;   // KAMS_FULL=1: scan the whole range
        }
        std::printf("=> %s 1%% loss at %.0f dB (2500 Hz), %zu bytes, %.1f s on air\n", params((Profile)p).name, thr, d.size(), burstSeconds((Profile)p, d));
    }
}
