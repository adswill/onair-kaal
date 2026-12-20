// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// KA-NARROW Lite 2: frames lost against SNR (in 2500 Hz).
// Usage: lite_sweep far|clear awgn|f1|f2|f22 [overs] [snr ...] [--need P] [--fec 0|1]   (f1: 1 ms / 1 Hz, f2: 2 ms / 1 Hz, f22: 2 ms / 2 Hz, two paths)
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
    double need = 0;
    for (int i = 4; i < argc; i++) {
        if (!std::strcmp(argv[i], "--need") && i + 1 < argc) { need = std::atof(argv[++i]); continue; }
        if (!std::strcmp(argv[i], "--fec") && i + 1 < argc) { lite::detail::fecKind = std::atoi(argv[++i]); continue; }
        snrs.push_back(std::atof(argv[i]));
    }
    if (snrs.empty()) snrs = {0, 3, 6, 9, 12};
    const int frames = 40;
    double delay = 0, spread = 0;
    const bool stat = !std::strncmp(mode, "s", 1) && std::strcmp(mode, "static") != 0 && mode[1] >= '0' && mode[1] <= '9';   // s<ms>: static two equal paths, no fading
    if (stat) delay = std::atof(mode + 1);
    if (mode[0] == 'F') std::sscanf(mode + 1, "%lf,%lf", &delay, &spread);   // F<ms>,<Hz>
    else if (!std::strcmp(mode, "f1")) { delay = 1; spread = 1; } else if (!std::strcmp(mode, "f2")) { delay = 2; spread = 1; } else if (!std::strcmp(mode, "f22")) { delay = 2; spread = 2; }
    int bad = 0;
    for (double snr : snrs) {
        int sent = 0, good = 0, starts = 0; double snrSum = 0; int snrN = 0;
        for (int o = 0; o < overs; o++) {
            std::mt19937 g(100 + o);
            lite::Modulator mod;
            auto x = mod.start(far);
            for (int b = 0; b < frames; b++) {
                lite::Frame f; f.far = far; f.seq = (uint8_t)b; f.end = b == frames - 1; f.data.resize(far ? lite::kFarData : lite::kClearData);
                for (auto& v : f.data) v = (uint8_t)g();
                sent++;
                const auto y = mod.frame(f); x.insert(x.end(), y.begin(), y.end());
            }
            const auto t = mod.finish(); x.insert(x.end(), t.begin(), t.end());
            double e = 0; for (auto& v : x) e += std::norm(v);
            const double pw = e / x.size();
            std::vector<cf> y = spread > 0 ? nt::watterson(x, delay, spread, g) : x;
            if (stat) { const size_t d = (size_t)std::lround(delay * 48.0); const double ph = 2 * 3.14159265358979 * (double)(g() % 1000) / 1000.0; const float ga = std::getenv("LITE_A") ? (float)std::atof(std::getenv("LITE_A")) : 0.7071f, gb = std::getenv("LITE_B") ? (float)std::atof(std::getenv("LITE_B")) : 0.7071f;
                const cf c((float)std::cos(ph) * gb, (float)std::sin(ph) * gb);
                for (size_t i = x.size(); i-- > 0;) y[i] = x[i] * ga + (i >= d ? c * x[i - d] : cf(0, 0)); }
            std::vector<cf> z(6000 + y.size() + 12000);
            const double off = ((double)(g() % 2001) - 1000.0) / 1000.0 * (std::getenv("LITE_OFF") ? std::atof(std::getenv("LITE_OFF")) : 60.0);
            for (size_t i = 0; i < y.size(); i++) { const double ph = 2 * 3.14159265358979 * off * (double)(6000 + i) / 48000.0; z[6000 + i] = y[i] * cf((float)std::cos(ph), (float)std::sin(ph)); }
            const double noise = pw * 48000.0 / 2500.0 / std::pow(10.0, snr / 10.0);
            std::normal_distribution<float> nd(0.f, (float)std::sqrt(noise / 2));
            for (auto& v : z) v += cf(nd(g), nd(g));
            if (std::getenv("LITE_PAT")) std::printf("\n");
            lite::Receiver rx;
            for (size_t at = 0; at < z.size(); at += 4096) rx.push(&z[at], std::min<size_t>(4096, z.size() - at));
            for (const auto& e2 : rx.take()) { if (std::getenv("LITE_PAT")) std::printf("%c", e2.kind == lite::Event::Start ? 'S' : e2.kind == lite::Event::End ? 'E' : e2.kind == lite::Event::Lost ? 'L' : e2.ok ? '+' : '.');
                if (e2.kind == lite::Event::Start) starts++; if (e2.kind == lite::Event::Frame) { snrSum += e2.snrDb; snrN++; if (e2.ok) good++; } }
        }
        std::printf("%s %s snr %5.1f dB: frames ok %d / %d (%.1f %%), overs found %d / %d, snr estimate %.1f\n", far ? "far" : "clear", mode, snr, good, sent, 100.0 * good / sent, starts, overs, snrN ? snrSum / snrN : 0.0);
        std::fflush(stdout);
        if (100.0 * good / sent < need) bad = 1;
    }
    return bad;
}
