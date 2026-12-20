// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KAPS: the SNR (in 2500 Hz) where the bank loses 1 % of full beacons (position, motion, telemetry, 20 character status), per profile, on a random channel
// with a carrier offset inside the search range. Usage: kaps_sweep [trials [ultra|balanced [start dB]]]  (one profile and a start closer to its edge make it much faster)
#include "../tests/narrow/narrow_test_channel.h"
#include "dect2/narrow/kaps.h"
#include <cstdio>
#include <cstdlib>
#include <string>
using namespace dect2;
static double lossAt(narrow::Profile p, double snr, int trials, unsigned seed) {
    kaps::Beacon b; b.call = "LY1KA-9"; b.lat = 54.6872; b.lon = 25.2797; b.icon = 5; b.hasMotion = true; b.altM = 100; b.speedKmh = 40; b.headingDeg = 200;
    b.hasTelemetry = true; b.batteryPct = 90; b.tempC = 12; b.status = "portable, on the hill";
    std::mt19937 g(seed);
    int bad = 0;
    for (int t = 0; t < trials; t++) {
        const int ch = (int)(g() % 11) - 5;
        const double off = ((double)(g() % 2001) - 1000.0) / 1000.0 * 0.8 * narrow::params(p).searchHz;
        const auto y = nt::channel(kaps::modulate(p, b, ch), 12000, 12000, off, snr, g);
        std::vector<narrow::cf> z(y);   // the channel's offset: nt::channel only added the carrier offset on top of the channel
        kaps::Bank bank;
        for (size_t at = 0; at < z.size(); at += 4096) bank.push(&z[at], std::min<size_t>(4096, z.size() - at));
        const auto h = bank.take(true);
        if (!(h.size() == 1 && h[0].channel == ch && h[0].beacon.call == b.call && h[0].beacon.status == b.status)) bad++;
    }
    return (double)bad / trials;
}
int main(int argc, char** argv) {
    const int trials = argc > 1 ? std::atoi(argv[1]) : 30;
    const narrow::Profile ps[2] = {narrow::Profile::Ultra, narrow::Profile::Balanced};
    double hi[2] = {-12, -2};
    const double lo[2] = {-26, -16};
    const int only = argc > 2 ? (std::string(argv[2]) == "ultra" ? 0 : 1) : -1;
    if (argc > 3) hi[only < 0 ? 0 : only] = std::atof(argv[3]);
    for (int i = 0; i < 2; i++) {
        if (only >= 0 && i != only) continue;
        double thr = 1e9;
        for (double s = hi[i]; s >= lo[i] - 1e-9; s -= 1.0) {
            const double l = lossAt(ps[i], s, trials, 300 + (unsigned)i);
            std::printf("%s snr %.0f loss %.0f%%\n", narrow::params(ps[i]).name, s, l * 100);
            std::fflush(stdout);
            if (l <= 0.01) thr = s; else break;
        }
        std::printf("=> %s 1%% loss at %.0f dB (2500 Hz)\n", narrow::params(ps[i]).name, thr);
    }
}
