// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The width detector on a 69 kHz wide signal in a fading channel. Two or three paths cut deep notches that wander through it; the width and the middle
// must come out as the signal's own once the notches have moved, not as those of the part that is left at the moment (a station at 6 MHz was not found
// for that reason). And two stations side by side stay two.
#include "width_detect.h"
#include <cmath>
#include <complex>
#include <cstdio>
#include <random>
#include <vector>

using C = std::complex<float>;
static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

int main() {
    constexpr double fs = 250000, kPi = 3.14159265358979;
    std::mt19937 g(5);
    std::normal_distribution<float> n;
    // noise of a given half width, by a long windowed sinc at fs
    auto band = [&](double half, size_t len) {
        constexpr int T = 401;
        std::vector<float> h(T);
        for (int i = 0; i < T; i++) { const double x = i - (T - 1) / 2.0; h[(size_t)i] = (float)((x == 0 ? 2 * half / fs : std::sin(2 * kPi * half / fs * x) / (kPi * x)) * (0.54 - 0.46 * std::cos(2 * kPi * i / (T - 1)))); }
        std::vector<C> w(len + T), y(len);
        for (auto& v : w) v = C(n(g), n(g));
        for (size_t i = 0; i < len; i++) { C s = 0; for (int k = 0; k < T; k++) s += h[(size_t)k] * w[i + (size_t)k]; y[i] = s; }
        return y;
    };
    const size_t len = (size_t)(12 * fs);
    const std::vector<C> x = band(34700, len + 100);
    kaalapp::WidthDetector d;
    d.configure(fs);
    std::vector<C> b(2500);
    uint64_t seq = 0;
    int seen = 0, right = 0;
    for (size_t at = 0; at + b.size() <= len; at += b.size()) {
        const double t = (double)at / fs;
        for (size_t i = 0; i < b.size(); i++) {   // 40 us and 96 us later, their phases turning once in 7 and 11 s
            const size_t k = at + i + 50;
            const double u = t + (double)i / fs;
            b[i] = x[k] + 0.9f * (C)std::polar(1.0, 2 * kPi * u / 7) * x[k - 10] + 0.5f * (C)std::polar(1.0, -2 * kPi * u / 11) * x[k - 24] + 0.004f * C(n(g), n(g));
        }
        d.feed(b.data(), b.size());
        const auto& r = d.result();
        if (r.seq == seq) continue;
        seq = r.seq;
        if (t < 4) continue;
        seen++;
        const bool ok = std::fabs(r.widthHz - 69400) < 7000 && std::fabs(r.centreHz) < 4000;
        right += ok;
        if (!ok) std::printf("%.1f s: %.1f kHz wide, middle %.1f kHz\n", t, r.widthHz / 1000, r.centreHz / 1000);
    }
    std::printf("fading: right %d of %d times\n", right, seen);
    CHECK(seen > 10 && right >= seen * 8 / 10);

    const std::vector<C> a = band(5000, (size_t)(3 * fs)), c = band(9000, (size_t)(3 * fs));   // 10 kHz wide at the centre, 18 kHz wide 18 kHz higher, 4 kHz between them
    d.reset();
    for (size_t at = 0; at + b.size() <= a.size(); at += b.size()) {
        for (size_t i = 0; i < b.size(); i++) b[i] = a[at + i] + (C)std::polar(1.0, 2 * kPi * 18000 * (double)(at + i) / fs) * c[at + i] + 0.004f * C(n(g), n(g));
        d.feed(b.data(), b.size());
    }
    std::printf("two stations: %.1f kHz wide, middle %.1f kHz\n", d.result().widthHz / 1000, d.result().centreHz / 1000);
    CHECK(std::fabs(d.result().widthHz - 10000) < 1500 && std::fabs(d.result().centreHz) < 700);
    std::printf(fails ? "FAILED\n" : "ok\n");
    return fails ? 1 : 0;
}
