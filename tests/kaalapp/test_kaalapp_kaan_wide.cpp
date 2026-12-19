// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KAAN stereo (app/kaalapp/kaan_wide.cpp) alone and in the app's automatic receiver: left and right come out apart, off tune, joined in the middle, in
// fading with echoes, with a transmitter whose clock runs differently and while the radio is retuned; noise and the old KAAN are never taken for it.
#include "auto_rx.h"
#include "kaan_wide.h"
#include "kaan_wide_signal.h"
#include <chrono>
#include <cstdio>
#include <kaan/kaan.h>
#include <random>

using namespace kaalapp;
using cf = std::complex<float>;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)
constexpr double k2Pi = 6.283185307179586;

// normal draws that are the same on every system (the polar method, as libstdc++ does it): Normal differs between
// standard libraries, so the fading and the noise here would otherwise be another channel on macOS than on Linux and Windows
template <class T> struct Normal {
    T mean, sd; bool have = false; T saved = 0;
    explicit Normal(T m = 0, T s = 1) : mean(m), sd(s) {}
    static T canon(std::mt19937& g) {
        T r;
        if constexpr (sizeof(T) == 4) r = (T)g() / (T)4294967296.0;
        else { long double s = (long double)g(); s += (long double)g() * 4294967296.0L; r = (T)(s / 18446744073709551616.0L); }
        return r >= 1 ? std::nextafter(T(1), T(0)) : r;
    }
    T operator()(std::mt19937& g) {
        if (have) { have = false; return saved * sd + mean; }
        T x, y, r2;
        do { x = 2 * canon(g) - 1; y = 2 * canon(g) - 1; r2 = x * x + y * y; } while (r2 > 1 || r2 == 0);
        const T k = std::sqrt(-2 * std::log(r2) / r2);
        saved = x * k; have = true;
        return y * k * sd + mean;
    }
};
static void noise(std::vector<cf>& z, double rms, unsigned seed) { std::mt19937 g(seed); Normal<float> d(0.f, (float)(rms / std::sqrt(2))); for (cf& v : z) v += cf(d(g), d(g)); }
static void move(std::vector<cf>& z, double hz, double rate) { for (size_t i = 0; i < z.size(); i++) z[i] *= cf(std::polar(1.0, k2Pi * std::fmod(hz * (double)i / rate, 1.0))); }
static double rms(const std::vector<cf>& z) { double p = 0; for (const cf& v : z) p += std::norm(v); return std::sqrt(p / (double)z.size()); }
// the power at hz and the whole power of one side of the sound from a to b seconds (a Hann window)
static void tone(const std::vector<float>& lr, int side, double a, double b, double hz, double& at, double& all) {
    std::complex<double> s = 0; double p = 0, w2 = 0, w1 = 0; const size_t i0 = (size_t)(a * 48000), n = (size_t)((b - a) * 48000);
    for (size_t i = 0; i < n && 2 * (i0 + i) + 1 < lr.size(); i++) { const double w = 0.5 - 0.5 * std::cos(k2Pi * (double)i / (double)n), x = lr[2 * (i0 + i) + (size_t)side]; s += w * x * std::polar(1.0, -k2Pi * hz * (double)i / 48000); w1 += w; w2 += w * w; p += w * w * x * x; }
    at = 2 * std::norm(s) / (w1 * w1 + 1e-30); all = p / (w2 + 1e-30);
}
struct Out { std::vector<float> lr; double lockedAt = -1; int unlocks = 0; KaanWideStatus st; double secs = 0; };
static Out demod(const std::vector<cf>& z, double rate) {
    Out o; KaanWideDemodulator d;
    CHECK(d.configure(rate), "configure(%.0f)", rate);
    bool was = false;
    const auto t0 = std::chrono::steady_clock::now();
    for (size_t i = 0; i < z.size(); i += 3000) {
        d.process(z.data() + i, std::min<size_t>(3000, z.size() - i), o.lr);
        const bool l = d.status().locked;
        if (l && o.lockedAt < 0) o.lockedAt = (double)i / rate;
        if (was && !l) o.unlocks++;
        was = l;
    }
    o.secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() / ((double)z.size() / rate);
    o.st = d.status();
    return o;
}
static const std::vector<KaanTone> kTones[2] = {{{110, 0.15}, {1030, 0.15}}, {{3100, 0.15}, {12040, 0.02}}};
static double pulse(double t) { return std::fmod(t, 0.5) < 0.3 ? 1 : 0.2; }
// left has 110 and 1030 Hz, right 3100 and 12040 Hz, and neither has the other's
static void checkStereo(const char* name, const Out& o, double a, double b, double tonesPart, double apartDb) {
    double p[4], all[2], x, dummy;
    const double hz[4] = {110, 1030, 3100, 12040};
    for (int i = 0; i < 4; i++) tone(o.lr, i / 2, a, b, hz[i], p[i], all[i / 2]);
    tone(o.lr, 1, a, b, 1030, x, dummy);
    const double left = 100 * (p[0] + p[1]) / all[0], right = 100 * (p[2] + p[3]) / all[1], apart = 10 * std::log10(p[1] / (x + 1e-30));
    std::printf("%s: locked after %.2f s (%d losses), offset %.0f Hz, SNR %.1f dB, clock %.1f ppm, tones are %.1f %% / %.1f %% of the sound, left to right %.0f dB, treble %.1f dB, %.2f %% of one core\n", name,
                o.lockedAt, o.unlocks, o.st.offsetHz, o.st.snrDb, o.st.clockPpm, left, right, apart, 10 * std::log10(p[3] / p[2]), 100 * o.secs);
    CHECK(o.lockedAt >= 0 && o.lockedAt < 1.5, "%s: locked after %.2f s", name, o.lockedAt);
    CHECK(o.unlocks == 0, "%s: lost %d times", name, o.unlocks);
    CHECK(left > tonesPart && right > tonesPart, "%s: tones only %.1f %% / %.1f %% of the sound", name, left, right);
    CHECK(apart > apartDb, "%s: left leaks into right, %.1f dB", name, apart);
    CHECK(std::fabs(10 * std::log10(p[3] / p[2]) + 17.5) < 2, "%s: treble %.1f dB, wanted -17.5", name, 10 * std::log10(p[3] / p[2]));
}

int main() {
    constexpr double R = 64000;
    const auto steady = [](double) { return 1.0; };
    const std::vector<cf> clean = kaanWideSignal(kTones, steady, 9, R);
    const double lev = rms(clean);
    {   // 1. off tune, some noise, joined at 2.137 s
        std::vector<cf> z(clean.begin() + (long)(2.137 * R), clean.end());
        move(z, 2300, R); noise(z, lev * std::pow(10, -25 / 20.0), 1);
        const Out o = demod(z, R);
        checkStereo("off tune, joined late", o, 2.5, 5.5, 97, 35);
        CHECK(std::fabs(o.st.offsetHz - 2300) < 60, "offset %.0f", o.st.offsetHz);
    }
    {   // 2. far off tune: the signal is moved into the middle first (its edge would otherwise be cut off)
        std::vector<cf> z = clean; move(z, 9000, R); noise(z, lev * 0.02, 2);
        checkStereo("9 kHz off tune", demod(z, R), 3, 7, 98, 35);
    }
    for (double off : {0.0, 12.5, 25.0, 225.0, -100.0, -1500.0, 5000.0, -9000.0})   // a perfect signal, exactly on a step of the receiver's spectrum or not: no noise decides a tie here
        for (double hiss : {0.0, 0.001}) {
            std::vector<cf> z(clean.begin(), clean.begin() + (long)(3 * R));
            move(z, off, R); if (hiss > 0) noise(z, lev * hiss, 3);
            const Out o = demod(z, R);
            CHECK(o.lockedAt >= 0 && o.lockedAt < 1 && o.unlocks == 0 && !o.lr.empty() && std::fabs(o.st.offsetHz - off) < 30, "a perfect signal at %.1f Hz: locked after %.2f s, %d losses, offset %.1f", off, o.lockedAt, o.unlocks, o.st.offsetHz);
        }
    {   // 3. loudness: a beat with 14 dB between loud and soft keeps it
        const std::vector<cf> z = kaanWideSignal(kTones, pulse, 7, R);
        const Out o = demod(z, R);
        std::vector<double> e;
        for (size_t i = 2 * 48000 * 2; i + 4800 < o.lr.size(); i += 960) { double p = 0; for (size_t j = 0; j < 960; j++) p += o.lr[i + j] * (double)o.lr[i + j]; e.push_back(p); }
        std::sort(e.begin(), e.end());
        const double db = 10 * std::log10(e[e.size() * 8 / 10] / e[e.size() / 5]);
        std::printf("beat: %.1f dB between loud and soft (sent 14)\n", db);
        CHECK(std::fabs(db - 14) < 1.5, "the beat is %.1f dB deep, sent 14", db);
    }
    {   // 4. two equally strong paths 1 ms apart, each fading by itself: holds, and the tones stay the sound
        std::mt19937 g(5); Normal<double> nd;
        std::vector<cf> z(clean.size());
        for (int path = 0; path < 2; path++) {
            std::complex<double> a[9]; double f[9], p = 0;
            for (int i = 0; i < 9; i++) { a[i] = {nd(g), nd(g)}; f[i] = (i - 4) * 0.09; a[i] *= std::exp(-f[i] * f[i] / 0.08); p += std::norm(a[i]); }
            const size_t late = path ? (size_t)(0.001 * R) : 0;
            for (size_t i = late; i < z.size(); i++) { std::complex<double> h = 0; for (int q = 0; q < 9; q++) h += a[q] * std::polar(1.0, k2Pi * f[q] * (double)i / R); z[i] += clean[i - late] * cf(h / std::sqrt(2 * p)); }
        }
        noise(z, lev * std::pow(10, -30 / 20.0), 4);
        const Out o = demod(z, R);
        double p, q, all; tone(o.lr, 0, 2.5, 8, 1030, p, all); tone(o.lr, 0, 2.5, 8, 110, q, all);
        double want, wall; { const Out c = demod(clean, R); tone(c.lr, 0, 2.5, 8, 1030, want, wall); }
        std::printf("echoes and fading: locked %d after %.2f s (%d losses), tones %.1f %% of the sound, level %.1f dB\n", (int)o.st.locked, o.lockedAt, o.unlocks, 100 * (p + q) / all, 10 * std::log10(all / wall));
        CHECK(o.st.locked && o.unlocks == 0, "lost in fading");
        CHECK((p + q) / all > 0.9 && std::fabs(10 * std::log10(all / wall)) < 1.5, "fading is heard: tones %.1f %%, level %.1f dB", 100 * (p + q) / all, 10 * std::log10(all / wall));
    }
    {   // 4b. HF at its worst (ITU poor): two equally strong paths 2 ms apart, each fading at 1 Hz, 20 dB of noise. The guide lines repeat every
        // 600 Hz, so an echo 2 ms away looks much like the copies every echo draws 1.67 ms off; the receiver must keep the real one, and in a
        // deep fade the band goes quiet rather than screech: the tones stay the sound on both sides, treble included.
        std::mt19937 g(9); Normal<double> nd;
        std::vector<cf> z(clean.size());
        for (int path = 0; path < 2; path++) {
            std::complex<double> a[9]; double f[9], p = 0;
            for (int i = 0; i < 9; i++) { a[i] = {nd(g), nd(g)}; f[i] = (i - 4) * 0.25; a[i] *= std::exp(-f[i] * f[i]); p += std::norm(a[i]); }
            const size_t late = path ? (size_t)(0.002 * R) : 0;
            for (size_t i = late; i < z.size(); i++) { std::complex<double> h = 0; for (int q = 0; q < 9; q++) h += a[q] * std::polar(1.0, k2Pi * f[q] * (double)i / R); z[i] += clean[i - late] * cf(h / std::sqrt(2 * p)); }
        }
        noise(z, lev * std::pow(10, -20 / 20.0), 7);
        const Out o = demod(z, R);
        double l1, l2, r1, r2, lall, rall;
        tone(o.lr, 0, 3, 8.5, 110, l1, lall); tone(o.lr, 0, 3, 8.5, 1030, l2, lall); tone(o.lr, 1, 3, 8.5, 3100, r1, rall); tone(o.lr, 1, 3, 8.5, 12040, r2, rall);
        std::printf("ITU poor HF: locked %d after %.2f s (%d losses), tones %.1f %% / %.1f %% of the sound\n", (int)o.st.locked, o.lockedAt, o.unlocks, 100 * (l1 + l2) / lall, 100 * (r1 + r2) / rall);
        CHECK(o.st.locked && o.unlocks == 0, "lost on poor HF");
        CHECK((l1 + l2) / lall > 0.8 && (r1 + r2) / rall > 0.8, "poor HF screeches: tones %.1f %% / %.1f %% of the sound", 100 * (l1 + l2) / lall, 100 * (r1 + r2) / rall);
    }
    {   // 5. a transmitter whose clock is 60 ppm fast
        std::vector<cf> z = kaanWideSignal(kTones, steady, 30, R, 60);
        noise(z, lev * 0.03, 6);
        const Out o = demod(z, R);
        double p, all; tone(o.lr, 1, 24, 28, 3100 * 1.00006, p, all);
        std::printf("clock 60 ppm off: measured %.1f, %d losses, tone %.1f %% of the right side\n", o.st.clockPpm, o.unlocks, 100 * p / all);
        CHECK(o.unlocks == 0 && p / all > 0.94 && std::fabs(std::fabs(o.st.clockPpm) - 60) < 15, "clock difference: measured %.1f, %d losses, tone %.1f %%", o.st.clockPpm, o.unlocks, 100 * p / all);
    }
    // the app's receiver
    constexpr double Q = 250000;
    std::vector<cf> wide = kaanWideSignal(kTones, steady, 6, Q);
    {   // 6. found and played; retuned by 5 kHz in the middle: the sound goes on; then the station goes off: silence, and searching again
        std::vector<cf> z = wide, gone((size_t)(5 * Q)); const size_t half = z.size() / 2;
        for (size_t i = half; i < z.size(); i++) z[i] *= cf(std::polar(1.0, -k2Pi * std::fmod(5000.0 * (double)i / Q, 1.0)));
        z.insert(z.end(), gone.begin(), gone.end());
        noise(z, rms(wide) * 0.05, 7);
        AutoReceiver rx; rx.setSilent(true); rx.configure(Q);
        std::vector<int16_t> heard; std::vector<size_t> tapAt;
        rx.setAudioTap([&](const int16_t* p, size_t n) { heard.insert(heard.end(), p, p + n); });
        double foundAt = -1; AutoView mid, after; size_t before = 0, later = 0, atEnd = 0;
        for (size_t i = 0; i < z.size(); i += 5000) {
            if (i == half) { rx.retuned(5000); before = heard.size(); }
            rx.feed(z.data() + i, std::min<size_t>(5000, z.size() - i));
            if (foundAt < 0 && !heard.empty()) foundAt = (double)i / Q;
            if (i + 5000 >= half + (size_t)(1.5 * Q) && !later) { later = heard.size(); mid = rx.view(); }
            if (i + 5000 >= wide.size() + (size_t)(1.0 * Q) && !atEnd) atEnd = heard.size();
        }
        after = rx.view();
        double tail = 0; for (size_t i = atEnd; i < heard.size(); i++) tail = std::max(tail, std::fabs(heard[i] / 32768.0));
        std::printf("app: first sound after %.2f s; '%s', %s, '%s', %.0f Hz, %.1f dB; %.2f s of sound in the 1.5 s after retuning; after the end: kind %d, loudest %.4f\n", foundAt, mid.stationName.c_str(),
                    mid.quality.c_str(), mid.format.c_str(), mid.bandwidthHz, (double)mid.snrDb, (double)(later - before) / 48000, (int)after.kind, tail);
        CHECK(foundAt >= 0 && foundAt < 1.5, "first sound after %.2f s", foundAt);
        CHECK(mid.kind == AutoKind::Music && mid.stationName == "KAAN" && mid.quality == "Stereo", "not shown as KAAN stereo");
        CHECK((double)(later - before) / 48000 > 1.3, "only %.2f s of sound in the 1.5 s after a small retune", (double)(later - before) / 48000);
        CHECK(after.kind == AutoKind::Searching && tail < 0.01, "after the end: kind %d, sound up to %.3f", (int)after.kind, tail);
    }
    {   // 7. noise, and three strong steady carriers: never taken
        for (int k = 0; k < 2; k++) {
            std::vector<cf> z((size_t)(10 * R));
            if (k) for (size_t i = 0; i < z.size(); i++) { const double t = (double)i / R; z[i] = cf(std::polar(0.6, k2Pi * std::fmod(1000 * t, 1.0)) + std::polar(0.36, k2Pi * std::fmod(800 * t, 1.0)) + std::polar(0.36, k2Pi * std::fmod(1225 * t, 1.0))); }
            noise(z, 0.1, 8);
            const Out o = demod(z, R);
            std::printf("%s: locked %d, %.2f %% of one core\n", k ? "three carriers" : "noise", o.lockedAt >= 0, 100 * o.secs);
            CHECK(o.lockedAt < 0 && o.lr.empty(), "taken for KAAN");
        }
    }
    if (fails) { std::printf("%d failure(s)\n", fails); return 1; }
    std::printf("OK\n");
    return 0;
}
