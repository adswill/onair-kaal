// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KAAL-FM (app/kaalapp/kaal_fm.h): what a plain FM discriminator hears (mono = L + R), the deviation and occupied band, the KAAL demodulator's
// stereo separation and pilot, and the standard RDS (PS, RadioText, clock) at 0 and +-2 kHz off tune with noise.
#include "kaal_fm.h"
#include "dect2/dsp/fftutil.h"
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <random>
#include <vector>

using namespace kaalapp;
using cd = std::complex<double>;

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)
constexpr double kPi = 3.14159265358979323846;
constexpr size_t kN = 1 << 18;   // the analysed piece at 456 kHz: 0.57 s

// zero-phase brick-wall band [lo, hi] Hz on a complex piece of kN samples at rate fs
static std::vector<cd> brick(const std::vector<cd>& x, double lo, double hi, double fs) {
    std::vector<dect2::cf32> f(kN);
    for (size_t i = 0; i < kN; i++) f[i] = dect2::cf32((float)x[i].real(), (float)x[i].imag());
    dect2::Fft fft((int)kN);
    fft.forward(f.data());
    for (size_t k = 0; k < kN; k++) { const double hz = (k < kN / 2 ? (double)k : (double)k - (double)kN) * fs / (double)kN; if (hz < lo || hz > hi) f[k] = 0; }
    fft.inverse(f.data());
    std::vector<cd> y(kN);
    for (size_t i = 0; i < kN; i++) y[i] = cd(f[i].real(), f[i].imag()) / (double)kN;
    return y;
}
static double power(const std::vector<cd>& x) { double p = 0; for (const cd& v : x) p += std::norm(v); return p / (double)x.size(); }
static double matchDb(const std::vector<double>& y, const std::vector<double>& r) {
    const size_t a = 2000, b = y.size() - 2000;
    double yr = 0, rr = 0;
    for (size_t i = a; i < b; i++) { yr += y[i] * r[i]; rr += r[i] * r[i]; }
    const double k = yr / rr;
    double e = 0, s = 0;
    for (size_t i = a; i < b; i++) { const double d = y[i] - k * r[i]; e += d * d; s += k * k * r[i] * r[i]; }
    return 10 * std::log10(s / (e + 1e-30));
}
static double toneDb(const std::vector<float>& x, size_t from, size_t n, int ch, double hz) {
    cd acc = 0;
    for (size_t i = 0; i < n; i++) acc += (double)x[(from + i) * 2 + (size_t)ch] * std::polar(1.0, -2 * kPi * hz / kKaalFmAudioRate * (double)i);
    return 20 * std::log10(2 * std::abs(acc) / (double)n + 1e-15);
}
// music-like stereo: 400 Hz left only, 1 kHz right only, shared tones and noise; `loud` adds a hot, bright wide-band part
static std::vector<float> programme(double seconds, bool loud) {
    const size_t n = (size_t)(seconds * kKaalFmAudioRate);
    std::vector<float> lr(2 * n);
    std::mt19937 rng(3);
    std::normal_distribution<float> nd(0.f, loud ? 0.25f : 0.02f);
    for (size_t i = 0; i < n; i++) {
        const double t = (double)i / kKaalFmAudioRate;
        const float mid = (float)(0.10 * std::sin(2 * kPi * 3000 * t) + (loud ? 0.4 : 0.05) * std::sin(2 * kPi * 9500 * t));
        lr[2 * i] = (float)(0.25 * std::sin(2 * kPi * 400 * t)) + mid + nd(rng);
        lr[2 * i + 1] = (float)(0.25 * std::sin(2 * kPi * 1000 * t)) + mid + nd(rng);
    }
    return lr;
}
static void modulate(const std::vector<float>& in, const KaalFmText& txt, std::vector<dect2::cf32>& z, std::vector<float>& mpx, std::vector<float>& mono) {
    KaalFmModulator mod;
    mod.setText(txt);
    std::mt19937 rng(5);
    const size_t frames = in.size() / 2;
    for (size_t at = 0; at < frames;) {
        const size_t b = std::min(frames - at, (size_t)(1 + rng() % 7000));
        mod.process(in.data() + 2 * at, b, z);
        mpx.insert(mpx.end(), mod.lastMpx().begin(), mod.lastMpx().end());
        mono.insert(mono.end(), mod.lastMono().begin(), mod.lastMono().end());
        at += b;
    }
}

int main() {
    KaalFmText sent;
    sent.ps = "KAAL FM"; sent.radioText = "Jamiroquai - Virtual Insanity"; sent.pi = 0xC4A1; sent.utc = 1765440000;
    // G1 + G3 on loud programme, G1 also on the plain one
    for (const bool loud : {false, true}) {
        const std::vector<float> in = programme(4.0, loud);
        std::vector<dect2::cf32> z;
        std::vector<float> mpx, mono;
        modulate(in, sent, z, mpx, mono);
        CHECK(z.size() == 2 * mpx.size(), "output %zu vs MPX %zu", z.size(), mpx.size());
        float peakIq = 0;
        for (const auto& v : z) peakIq = std::max({peakIq, std::fabs(v.real()), std::fabs(v.imag())});
        CHECK(peakIq <= 1.0f, "the output leaves +-1: %.3f", (double)peakIq);
        const size_t from = z.size() - kN - 4000;
        std::vector<cd> zz(kN);
        for (size_t i = 0; i < kN; i++) zz[i] = cd(z[from + i].real(), z[from + i].imag());
        // a plain discriminator (the phase step), the band of a mono receiver (15 kHz)
        std::vector<cd> f(kN);
        for (size_t i = 1; i < kN; i++) f[i] = std::arg(zz[i] * std::conj(zz[i - 1])) * kKaalFmRate / (2 * kPi * kKaalFmDeviationHz);
        const std::vector<cd> mo = brick(f, -kKaalFmAudioHz, kKaalFmAudioHz, kKaalFmRate);
        std::vector<cd> m0(kN);
        for (size_t i = 0; i < kN; i += 2) m0[i] = 2.0 * mono[(from + i) / 2];   // L+R as sent, zero-stuffed to the output rate (the brick interpolates)
        const std::vector<cd> mr = brick(m0, -kKaalFmAudioHz, kKaalFmAudioHz, kKaalFmRate);
        std::vector<double> y, r;
        for (size_t i = 0; i < kN; i += 2) { y.push_back(mo[i].real()); r.push_back(mr[i].real()); }
        const double db = matchDb(y, r);
        std::printf("G1 %s: plain FM discriminator, mono vs L+R: %.1f dB\n", loud ? "loud" : "plain", db);
        CHECK(db > 30, "the mono a plain FM receiver plays is not L+R: %.1f dB", db);
        // G3: deviation from the MPX, and as a receiver sees it (discriminator band-limited to the MPX's 60 kHz)
        float pk = 0;
        for (float v : mpx) pk = std::max(pk, std::fabs(v));
        const std::vector<cd> fb = brick(f, -60000, 60000, kKaalFmRate);
        double pkRx = 0;
        for (size_t i = 100; i + 100 < kN; i++) pkRx = std::max(pkRx, std::fabs(fb[i].real()));
        const double out = 10 * std::log10(std::max(1e-30, power(zz) - power(brick(zz, -kKaalFmEdgeHz, kKaalFmEdgeHz, kKaalFmRate))) / power(zz));
        std::printf("G3 %s: peak deviation %.2f kHz (MPX), %.2f kHz (received), outside +-100 kHz %.1f dB\n", loud ? "loud" : "plain", pk * 75.0, pkRx * 75.0, out);
        CHECK(pk <= 1.0f && pkRx <= 1.01, "deviation over 75 kHz: %.2f / %.2f kHz", pk * 75.0, pkRx * 75.0);
        CHECK(out < -40, "power outside +-100 kHz: %.1f dB", out);
        if (!loud) {   // G2 + G4: the KAAL demodulator, also off tune with noise
            for (const double off : {0.0, 2000.0, -2000.0}) {
                std::vector<dect2::cf32> rx(z.size());
                std::mt19937 rng(9);
                std::normal_distribution<float> nd(0.f, 0.7f * 0.05f);   // carrier to noise about 23 dB over 456 kHz
                for (size_t i = 0; i < z.size(); i++) rx[i] = z[i] * std::polar(1.f, (float)(2 * kPi * off / kKaalFmRate * (double)i)) + dect2::cf32(nd(rng), nd(rng));
                KaalFmDemodulator dem;
                std::vector<float> lr;
                for (size_t at = 0; at < rx.size(); at += 9120) dem.process(rx.data() + at, std::min<size_t>(9120, rx.size() - at), lr);
                const size_t n = 48000, a = lr.size() / 2 - n - 2000;
                const double lL = toneDb(lr, a, n, 0, 400), lR = toneDb(lr, a, n, 0, 1000), rL = toneDb(lr, a, n, 1, 400), rR = toneDb(lr, a, n, 1, 1000);
                const KaalFmText got = dem.text();
                std::printf("off %+.0f Hz: stereo %d pilot %.3f offset %.0f Hz | L: 400 %.1f 1k %.1f | R: 400 %.1f 1k %.1f dB | RDS %llu groups PI %04X PS '%s' RT '%s' utc %u\n",
                            off, dem.stereo(), (double)dem.pilotLevel(), dem.carrierOffsetHz(), lL, lR, rL, rR, (unsigned long long)dem.rdsGroups(), got.pi, got.ps.c_str(), got.radioText.c_str(), got.utc);
                CHECK(dem.stereo() && std::fabs(dem.pilotLevel() - kKaalFmPilotLevel) < 0.01, "no pilot (off %.0f)", off);
                CHECK(std::fabs(dem.carrierOffsetHz() - off) < 100, "offset %.0f Hz, expected %.0f", dem.carrierOffsetHz(), off);
                if (off == 0) {
                    std::printf("G2: separation 400 Hz %.1f dB, 1 kHz %.1f dB\n", lL - rL, rR - lR);
                    CHECK(lL - rL > 30 && rR - lR > 30, "stereo separation below 30 dB");
                }
                CHECK(got.ps == "KAAL FM " && got.radioText == sent.radioText && got.utc == sent.utc && got.pi == sent.pi, "G4: RDS text wrong (off %.0f)", off);
            }
        }
    }
    if (fails) { std::printf("%d failed\n", fails); return 1; }
    std::puts("OK");
    return 0;
}
