// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KAAN in the app's automatic receiver (app/kaalapp/auto_rx.cpp): a KAAN signal (1 kHz tone with quiet passages, 300 Hz off tune, some noise)
// at 48 kHz is found and played as KAAN; noise alone is never taken. Also prints what the KAAN demodulator costs per second of input.
#include "auto_rx.h"
#include "dect2/dsp/resampler.h"
#include <kaan/kaan.h>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

using namespace kaalapp;

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)

constexpr double kPi = 3.14159265358979323846;
constexpr double kRate = 48000;

// ~12 s of KAAN at 24 kHz: a 1 kHz tone, quiet for the first 0.5 s of every 3 s
static std::vector<kaan::cf> kaanSignal(double seconds) {
    const size_t n = (size_t)(seconds * kaan::kFs);
    std::vector<float> a(n);
    for (size_t i = 0; i < n; i++) {
        const double t = (double)i / kaan::kFs;
        a[i] = std::fmod(t, 3.0) >= 0.5 ? (float)(0.3 * std::sin(2 * kPi * 1000 * t)) : 0.f;
    }
    kaan::Modulator mod;
    std::vector<kaan::cf> out(n);
    for (size_t at = 0; at < n; at += 2400) mod.process(a.data() + at, std::min<size_t>(2400, n - at), out.data() + at);
    return out;
}

// 24 -> 48 kHz, moved by offsetHz, with complex noise snrDb below the signal's power
static std::vector<dect2::cf32> toInput(const std::vector<kaan::cf>& s, double offsetHz, double snrDb, unsigned seed) {
    dect2::RationalResampler up;
    up.configure(kaan::kFs, kRate);
    std::vector<dect2::cf32> in(s.begin(), s.end()), o;
    up.process(in.data(), in.size(), o);
    double p = 0;
    for (const auto& v : o) p += std::norm(v);
    p /= (double)std::max<size_t>(1, o.size());
    std::mt19937 g(seed);
    std::normal_distribution<float> nd(0.f, (float)std::sqrt(p * std::pow(10.0, -snrDb / 10) / 2));
    for (size_t i = 0; i < o.size(); i++) {
        const double ph = 2 * kPi * offsetHz * (double)i / kRate;
        o[i] = o[i] * dect2::cf32((float)std::cos(ph), (float)std::sin(ph)) + dect2::cf32(nd(g), nd(g));
    }
    return o;
}

struct Run { AutoView v; size_t tapped = 0; double secs = 0; std::vector<int16_t> last; };
static Run feedAll(const std::vector<dect2::cf32>& z) {
    Run r;
    AutoReceiver rx;
    rx.setSilent(true);
    rx.configure(kRate);
    rx.setAudioTap([&](const int16_t* p, size_t n) { r.tapped += n; r.last.insert(r.last.end(), p, p + n); if (r.last.size() > 48000) r.last.erase(r.last.begin(), r.last.end() - 48000); });
    const auto t0 = std::chrono::steady_clock::now();
    for (size_t at = 0; at < z.size(); at += 4096) rx.feed(z.data() + at, std::min<size_t>(4096, z.size() - at));
    r.secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    r.v = rx.view();
    return r;
}

int main() {
    const std::vector<kaan::cf> sig = kaanSignal(12.0);
    // 0. what the demodulator costs: on noise (searching) and on the signal, per second of input
    {
        std::mt19937 g(7);
        std::normal_distribution<float> nd(0.f, 0.1f);
        std::vector<kaan::cf> noise(sig.size());
        for (auto& v : noise) v = kaan::cf(nd(g), nd(g));
        for (int k = 0; k < 2; k++) {
            const std::vector<kaan::cf>& x = k ? sig : noise;
            kaan::Demodulator d;
            std::vector<float> l(2400), r(2400);
            const auto t0 = std::chrono::steady_clock::now();
            for (size_t at = 0; at + 2400 <= x.size(); at += 2400) d.process(x.data() + at, 2400, l.data(), r.data());
            const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            std::printf("KAAN demodulator on %s: %.1f %% of one core (%.3f s for %.1f s), locked %d\n", k ? "the signal" : "noise",
                        100 * s / ((double)x.size() / kaan::kFs), s, (double)x.size() / kaan::kFs, (int)d.status().locked);
        }
    }
    // 1. a KAAN signal is found and played as KAAN
    {
        const Run r = feedAll(toInput(sig, 300, 25, 1));
        std::printf("KAAN: kind %d, station '%s', %s, '%s', snr %.1f dB, bw %.0f Hz, %zu samples played, %.2f s for 12 s\n", (int)r.v.kind,
                    r.v.stationName.c_str(), r.v.quality.c_str(), r.v.format.c_str(), (double)r.v.snrDb, r.v.bandwidthHz, r.tapped, r.secs);
        CHECK(r.v.kind == AutoKind::Music && r.v.stationName == "KAAN" && r.v.profileText == "KAAN" && r.v.quality == "Mono", "the auto receiver did not pick KAAN");
        CHECK(r.v.bandwidthHz == kaan::kChannelHz, "KAAN bandwidth %.0f", r.v.bandwidthHz);
        CHECK(r.tapped > 48000, "KAAN was not played (%zu samples)", r.tapped);
        CHECK(r.v.level > 0.05f, "KAAN level %.3f", (double)r.v.level);
        // the last second played is the 1 kHz tone: most of its power at 1 kHz (Goertzel)
        double all = 0, re = 0, im = 0;
        for (size_t i = 0; i < r.last.size(); i++) {
            const double x = r.last[i] / 32768.0, ph = 2 * kPi * 1000 * (double)i / kRate;
            all += x * x; re += x * std::cos(ph); im += x * std::sin(ph);
        }
        const double tone = 2 * (re * re + im * im) / (double)std::max<size_t>(1, r.last.size());
        std::printf("last second played: %.1f %% of its power at 1 kHz, rms %.3f\n", 100 * tone / std::max(1e-30, all), std::sqrt(all / std::max<size_t>(1, r.last.size())));
        CHECK(tone > 0.8 * all && all > 1e-3 * (double)r.last.size(), "the played sound is not the 1 kHz tone");
    }
    // 2. noise alone: nothing is taken, nothing played
    {
        std::mt19937 g(3);
        std::normal_distribution<float> nd(0.f, 0.05f);
        std::vector<dect2::cf32> z((size_t)(12 * kRate));
        for (auto& v : z) v = dect2::cf32(nd(g), nd(g));
        const Run r = feedAll(z);
        std::printf("noise: kind %d, station '%s', %zu samples played\n", (int)r.v.kind, r.v.stationName.c_str(), r.tapped);
        CHECK(r.v.kind == AutoKind::Searching && r.tapped == 0, "noise was taken as a station");
    }
    if (fails) { std::printf("%d failure(s)\n", fails); return 1; }
    std::printf("OK\n");
    return 0;
}
