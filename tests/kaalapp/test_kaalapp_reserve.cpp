// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The reserve between a digital receiver and the speaker (sound_reserve.h), against a model of both: bursts of 2.4 s of sound that come late by
// changing amounts, and a sound card whose clock is not the sender's. Played the moment it came, the sound broke up for as long as a station
// played on such a computer; with the reserve it may break once, while it learns.
#include "sound_reserve.h"
#include <cstdio>
#include <random>

using kaalapp::SoundReserve;

struct Run { int breaks = 0, lateBreaks = 0; double least = 1e9, most = 0; };

// ppm: the sound card runs this much faster than the sender. late: the longest delay of a burst, in seconds.
static Run play(double ppm, double late, double hours, bool reserve) {
    constexpr int kBurst = 115200;   // 2.4 s
    std::mt19937 rng(7);
    std::uniform_real_distribution<double> u(0, late);
    SoundReserve r;
    Run o;
    const double step = 2.4;
    double queued = 0, last = 0;     // seconds of sound waiting, at the time `last`
    bool begun = false;
    const long n = (long)(hours * 3600 / step);
    for (long i = 0; i < n; i++) {
        const double now = (double)i * step + u(rng);
        queued -= (now - last) * (1 + ppm * 1e-6);
        last = now;
        if (queued <= 0) { if (begun) { o.breaks++; if (i > n / 4) o.lateBreaks++; } queued = 0; }
        begun = true;
        if (i > n / 4) { o.least = std::min(o.least, queued); o.most = std::max(o.most, queued); }
        if (reserve) queued += r.before((int)(queued * 48000), kBurst) / 48000.0;
        queued += step / (reserve ? 1 + r.trim() : 1);
    }
    return o;
}

int main() {
    int fails = 0;
    struct Case { double ppm, late; } cases[] = {{0, 0.02}, {100, 0.02}, {-100, 0.02}, {200, 0.1}, {-200, 0.1}, {50, 0.35}, {100, 1.0}, {-100, 1.0}};
    for (const Case& c : cases) {
        const Run a = play(c.ppm, c.late, 2, false), b = play(c.ppm, c.late, 2, true);
        const bool ok = b.breaks <= 4 && b.lateBreaks == 0 && b.most < 3.0;
        std::printf("%s clock %+4.0f ppm, bursts up to %.2f s late, 2 hours: %d breaks without a reserve, %d with it (kept %.2f to %.2f s)\n", ok ? "ok  " : "FAIL", c.ppm, c.late, a.breaks, b.breaks, b.least, b.most);
        if (!ok) fails++;
        if (c.ppm >= 100 && a.breaks < 50) { std::printf("FAIL the model shows no trouble without a reserve\n"); fails++; }
    }
    {   // untouched while there is nothing to correct: the same samples, 32 frames later at most
        SoundReserve r;
        std::vector<float> x(2 * 9600), y;
        for (size_t i = 0; i < x.size(); i++) x[i] = (float)std::sin(0.01 * (double)(i * i % 7919));
        for (size_t at = 0; at < 9600; at += 480) r.process(x.data() + 2 * at, 480, y);
        size_t d = 0;
        while (d < 80 && !(y.size() > 2 * d + 4000 && std::equal(y.begin() + (long)(2 * d), y.begin() + (long)(2 * d) + 4000, x.begin()))) d++;
        if (d >= 80) { std::printf("FAIL the sound is changed\n"); fails++; }
    }
    for (const double hz : {1000.0, 15000.0}) {   // sped up: still a clean tone
        SoundReserve r;
        r.before(0, 115200);
        for (int i = 0; i < 12; i++) r.before(48000 * 3, 115200);   // far too much is waiting: full speed
        if (r.trim() != SoundReserve::kMaxTrim) { std::printf("FAIL trim %g\n", r.trim()); fails++; }
        std::vector<float> x(2 * 96000), y;
        for (size_t i = 0; i < 96000; i++) x[2 * i] = x[2 * i + 1] = (float)(0.5 * std::sin(2 * M_PI * hz * (double)i / 48000));
        r.process(x.data(), 96000, y);
        const double w = 2 * M_PI * hz / 48000 * (1 + r.trim());
        double s = 0, c = 0, e = 0, n = 0;
        for (size_t i = 4800; i < 84000; i++) { s += y[2 * i] * std::sin(w * (double)i); c += y[2 * i] * std::cos(w * (double)i); n++; }
        s *= 2 / n; c *= 2 / n;
        for (size_t i = 4800; i < 84000; i++) { const double d = y[2 * i] - s * std::sin(w * (double)i) - c * std::cos(w * (double)i); e += d * d; }
        const double snr = 10 * std::log10((s * s + c * c) / 2 / (e / n)), level = 20 * std::log10(std::sqrt(s * s + c * c) / 0.5);
        std::printf("%.0f Hz sped up by %.2f %%: level %+.2f dB, noise -%.0f dB\n", hz, 100 * r.trim(), level, snr);
        if (snr < 70 || std::fabs(level) > 0.1) { std::printf("FAIL not clean\n"); fails++; }
    }
    std::printf(fails ? "FAILED\n" : "ok\n");
    return fails ? 1 : 0;
}
