// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KA-NARROW Lite: voice superframes lost against SNR (in 2500 Hz).
// Usage: lite_sweep far|clear awgn|f1|f2|f22 [overs] [snr ...]   (f1: 1 ms / 1 Hz, f2: 2 ms / 1 Hz, f22: 2 ms / 2 Hz Watterson-like, two paths)
#include "../tests/narrow/narrow_test_channel.h"
#include "dect2/narrow/lite.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
using namespace dect2::narrow;
int main(int argc, char** argv) {
    const bool far = argc > 1 && !std::strcmp(argv[1], "far");
    const char* mode = argc > 2 ? argv[2] : "awgn";
    const int overs = argc > 3 ? std::atoi(argv[3]) : 8;
    std::vector<double> snrs;
    double need = 0;   // --need P: exit 1 when a point is under P % of the superframes (ctest gates)
    for (int i = 4; i < argc; i++) { if (!std::strcmp(argv[i], "--need") && i + 1 < argc) { need = std::atof(argv[++i]); continue; } snrs.push_back(std::atof(argv[i])); }
    if (snrs.empty()) snrs = {0, 3, 6, 9, 12};
    const int blocks = 6;
    double delay = 0, spread = 0;
    if (!std::strcmp(mode, "f1")) { delay = 1; spread = 1; } else if (!std::strcmp(mode, "f2")) { delay = 2; spread = 1; } else if (!std::strcmp(mode, "f22")) { delay = 2; spread = 2; }
    int bad = 0;
    for (double snr : snrs) {
        int sent = 0, good = 0, starts = 0;
        for (int o = 0; o < overs; o++) {
            std::mt19937 g(100 + o);
            lite::Modulator mod;
            auto x = mod.start();
            for (int b = 0; b < blocks; b++) {
                std::vector<lite::Super> sv((size_t)lite::kSupersPerBlock);
                for (size_t k = 0; k < sv.size(); k++) {
                    auto& sf = sv[k];
                    sf.far = far; sf.seq = (uint8_t)(b * lite::kSupersPerBlock + k); sf.end = b == blocks - 1 && k + 1 == sv.size(); sf.area.resize(far ? lite::kFarAreaBytes : lite::kAreaBytes);
                    for (auto& v : sf.area) v = (uint8_t)g();
                    sent++;
                }
                const auto y = mod.block(sv); x.insert(x.end(), y.begin(), y.end());
            }
            const auto t = mod.finish(); x.insert(x.end(), t.begin(), t.end());
            double e = 0; for (auto& v : x) e += std::norm(v);
            const double pw = e / x.size();
            std::vector<cf> y = spread > 0 ? nt::watterson(x, delay, spread, g) : x;
            std::vector<cf> z(6000 + y.size() + 12000);
            const double off = ((double)(g() % 2001) - 1000.0) / 1000.0 * 60.0;
            for (size_t i = 0; i < y.size(); i++) { const double ph = 2 * 3.14159265358979 * off * (double)(6000 + i) / 48000.0; z[6000 + i] = y[i] * cf((float)std::cos(ph), (float)std::sin(ph)); }
            const double noise = pw * 48000.0 / 2500.0 / std::pow(10.0, snr / 10.0);
            std::normal_distribution<float> nd(0.f, (float)std::sqrt(noise / 2));
            for (auto& v : z) v += cf(nd(g), nd(g));
            lite::Receiver rx;
            for (size_t at = 0; at < z.size(); at += 4096) rx.push(&z[at], std::min<size_t>(4096, z.size() - at));
            for (const auto& e2 : rx.take()) { if (e2.kind == lite::Event::Start) starts++; if (e2.kind == lite::Event::Frame && e2.ok) good++; }
        }
        std::printf("%s %s snr %5.1f dB: superframes ok %d / %d (%.0f %%), overs found %d / %d\n", far ? "far" : "clear", mode, snr, good, sent, 100.0 * good / sent, starts, overs);
        std::fflush(stdout);
        if (100.0 * good / sent < need) bad = 1;
    }
    return bad;
}
