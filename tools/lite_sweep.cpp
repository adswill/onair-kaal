// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KA-NARROW Lite: superframe loss against SNR (in 2500 Hz). Usage: lite_sweep [awgn|fading|poor] [overs] [snr ...]
#include "../tests/narrow/narrow_test_channel.h"
#include "dect2/narrow/lite.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
using namespace dect2::narrow;
int main(int argc, char** argv) {
    const char* mode = argc > 1 ? argv[1] : "awgn";
    const int overs = argc > 2 ? std::atoi(argv[2]) : 4;
    std::vector<double> snrs;
    for (int i = 3; i < argc; i++) snrs.push_back(std::atof(argv[i]));
    if (snrs.empty()) snrs = {0, 3, 6, 9, 12};
    const int supers = 8;
    for (double snr : snrs) {
        int sent = 0, good = 0, starts = 0;
        for (int o = 0; o < overs; o++) {
            std::mt19937 g(100 + o);
            lite::Modulator mod;
            auto x = mod.start();
            for (int s = 0; s < supers; s++) {
                lite::Super sf; sf.seq = (uint8_t)s; sf.end = s == supers - 1; sf.area.resize(lite::kAreaBytes);
                for (auto& b : sf.area) b = (uint8_t)g();
                const auto y = mod.super(sf); x.insert(x.end(), y.begin(), y.end());
            }
            const auto t = mod.finish(); x.insert(x.end(), t.begin(), t.end());
            double e = 0; for (auto& v : x) e += std::norm(v);
            const double pw = e / x.size();
            std::vector<cf> y;
            if (!std::strcmp(mode, "fading")) y = nt::watterson(x, 1.0, 1.0, g);
            else if (!std::strcmp(mode, "poor")) y = nt::watterson(x, 2.0, 1.0, g);
            else y = x;
            std::vector<cf> z(6000 + y.size() + 12000);
            const double off = ((double)(g() % 2001) - 1000.0) / 1000.0 * 60.0;
            for (size_t i = 0; i < y.size(); i++) { const double ph = 2 * 3.14159265358979 * off * (double)(6000 + i) / 48000.0; z[6000 + i] = y[i] * cf((float)std::cos(ph), (float)std::sin(ph)); }
            const double noise = pw * 48000.0 / 2500.0 / std::pow(10.0, snr / 10.0);
            std::normal_distribution<float> nd(0.f, (float)std::sqrt(noise / 2));
            for (auto& v : z) v += cf(nd(g), nd(g));
            lite::Receiver rx;
            for (size_t at = 0; at < z.size(); at += 4096) rx.push(&z[at], std::min<size_t>(4096, z.size() - at));
            sent += supers;
            for (const auto& e2 : rx.take()) { if (e2.kind == lite::Event::Start) starts++; if (e2.kind == lite::Event::Frame && e2.ok) good++; }
        }
        std::printf("%s snr %5.1f dB: superframes ok %d / %d (%.0f %%), overs found %d / %d\n", mode, snr, good, sent, 100.0 * good / sent, starts, overs);
        std::fflush(stdout);
    }
}
