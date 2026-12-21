// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// Developer tool: CPU cost of KAAL-Lite (Instant far / Instant clear) as a share of one core at real time. Each row is the CPU time of one thread to
// handle N seconds of signal, divided by N.
//   lite_bench [SECONDS=20]
// tx: LiteTx::step in 20 ms steps while talking; rx idle: LiteLane on noise only; rx over: LiteLane on a talking over (decoding and the voice decoder).
#include "lite_lane.h"
#include "lite_tx.h"
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <random>
#include <vector>
using namespace kaalapp;

static double thrCpu() { timespec ts; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts); return (double)ts.tv_sec + 1e-9 * (double)ts.tv_nsec; }
static std::vector<float> voice(size_t n) {
    std::vector<float> v(n);
    for (size_t i = 0; i < n; i++) {
        const double t = (double)i / 48000, f0 = 120 + 20 * std::sin(2 * M_PI * 2 * t);
        double s = 0;
        for (int h = 1; h < 25; h++) s += std::sin(2 * M_PI * f0 * h * t) / h * (1.0 + 2.0 * std::exp(-std::pow((f0 * h - 700) / 200, 2)) + 1.5 * std::exp(-std::pow((f0 * h - 1200) / 250, 2)));
        v[i] = (float)(0.25 * s * (0.6 + 0.4 * std::sin(2 * M_PI * 3 * t)));
    }
    return v;
}
int main(int argc, char** argv) {
    const double secs = argc > 1 ? std::atof(argv[1]) : 20;
    const size_t total = (size_t)(secs * 48000), step = 960;
    const std::vector<float> mic = voice(total);
    std::mt19937 g(5);
    std::normal_distribution<float> nd(0.f, 0.01f);
    for (int far = 1; far >= 0; far--) {
        const char* name = far ? "Instant far" : "Instant clear";
        LiteTx tx(far != 0);
        tx.setCallsign("KAAL1");
        tx.setPtt(true);
        std::vector<std::complex<float>> air;
        double c0 = thrCpu();
        for (size_t at = 0; at + step <= total; at += step) { const auto y = tx.step(step, mic.data() + at); air.insert(air.end(), y.begin(), y.end()); }
        const double txCpu = thrCpu() - c0;
        tx.setPtt(false);
        for (int i = 0; i < 100; i++) { const auto y = tx.step(step, nullptr); air.insert(air.end(), y.begin(), y.end()); }
        std::vector<std::complex<float>> noise(total);
        for (auto& v : noise) v = {nd(g), nd(g)};
        {
            LiteLane lane; lane.configure(48000); lane.setPlay(0.5f, true, true, nullptr);
            c0 = thrCpu();
            for (size_t at = 0; at + 480 <= noise.size(); at += 480) lane.feed(&noise[at], 480);
            std::printf("%-14s rx idle   %5.2f %% of one core\n", name, 100 * (thrCpu() - c0) / secs);
        }
        {
            for (size_t i = 0; i < air.size(); i++) air[i] += std::complex<float>(nd(g) * 0.1f, nd(g) * 0.1f);
            LiteLane lane; lane.configure(48000); lane.setPlay(0.5f, true, true, nullptr);
            c0 = thrCpu();
            for (size_t at = 0; at + 480 <= air.size(); at += 480) lane.feed(&air[at], 480);
            const double rxCpu = thrCpu() - c0;
            std::printf("%-14s tx talking %5.2f %%   rx over %5.2f %% (%zu heard overs %d)\n", name, 100 * txCpu / secs, 100 * rxCpu / ((double)air.size() / 48000), air.size(), lane.view().overs);
        }
    }
    return 0;
}
