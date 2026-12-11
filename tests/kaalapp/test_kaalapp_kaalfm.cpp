// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KAAL-FM (app/kaalapp/kaal_fm.h): what a plain FM discriminator hears (mono = L + R), the deviation and occupied band, the KAAL demodulator's
// stereo separation and pilot, and the standard RDS (PS, RadioText, clock) at 0 and +-2 kHz off tune with noise.
#include "kaal_fm.h"
#include "dect2/dsp/fftutil.h"
#include "dect2/kaalm/generator.h"
#include "dect2/kaalm/receiver.h"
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

// the best normalised correlation of the piece y against x over every lag (one channel of interleaved stereo each)
static double bestCorr(const std::vector<float>& x, const std::vector<float>& y) {
    size_t n = 1;
    while (n < x.size() / 2 + y.size() / 2) n <<= 1;
    std::vector<dect2::cf32> a(n), b(n);
    for (size_t i = 0; i < x.size() / 2; i++) a[i] = x[2 * i];
    for (size_t i = 0; i < y.size() / 2; i++) b[i] = y[2 * i];
    dect2::Fft f((int)n);
    f.forward(a.data()); f.forward(b.data());
    for (size_t i = 0; i < n; i++) a[i] *= std::conj(b[i]);
    f.inverse(a.data());
    size_t lag = 0;
    for (size_t i = 0; i < n; i++) if (a[i].real() > a[lag].real()) lag = i;
    double xy = 0, xx = 0, yy = 0;
    for (size_t i = 0; i < y.size() / 2 && lag + i < x.size() / 2; i++) { const double u = x[2 * (lag + i)], v = y[2 * i]; xy += u * v; xx += u * u; yy += v * v; }
    return xy / std::sqrt(xx * yy + 1e-30);
}
// an SDR++-style WFM receiver on a piece of kN samples: channel filter +-100 kHz, discriminator, mono (15 kHz), and the stereo difference
// (the pilot found by a narrow band-pass, doubled to 38 kHz, the product filtered to 15 kHz); both in deviation units at 456 kHz
static void sdrpp(const std::vector<cd>& zz, std::vector<double>& mono, std::vector<double>& diff) {
    const std::vector<cd> ch = brick(zz, -kKaalFmEdgeHz, kKaalFmEdgeHz, kKaalFmRate);
    std::vector<cd> f(kN);
    for (size_t i = 1; i < kN; i++) f[i] = std::arg(ch[i] * std::conj(ch[i - 1])) * kKaalFmRate / (2 * kPi * kKaalFmDeviationHz);
    const std::vector<cd> mo = brick(f, -kKaalFmAudioHz, kKaalFmAudioHz, kKaalFmRate);
    const std::vector<cd> pil = brick(f, 18500, 19500, kKaalFmRate);
    std::vector<cd> prod(kN);
    for (size_t i = 0; i < kN; i++) prod[i] = 2 * f[i].real() * std::cos(2 * std::arg(pil[i]));
    const std::vector<cd> d = brick(prod, -kKaalFmAudioHz, kKaalFmAudioHz, kKaalFmRate);
    mono.resize(kN); diff.resize(kN);
    for (size_t i = 0; i < kN; i++) { mono[i] = mo[i].real(); diff[i] = d[i].real(); }
}
static double toneAt(const std::vector<double>& x, size_t from, size_t n, double hz) {
    cd acc = 0;
    for (size_t i = 0; i < n; i++) acc += x[from + i] * std::polar(1.0, -2 * kPi * hz / kKaalFmRate * (double)i);
    return 20 * std::log10(2 * std::abs(acc) / (double)n + 1e-15);
}

// G5 .. G8: the KAAL tag (service B) beside the FM signal
static void tagGates() {
    using namespace dect2::kaalm;
    const ProfileId pid = (ProfileId)kKaalFmTagProfile;
    Generator g;
    g.setProfile(pid);
    g.setImprint("KAAL");
    SlotInput in;
    in.channels = 2; in.name = "KAAL B";
    const size_t bn = 48000 * 8;
    in.pcm.resize(2 * bn);
    std::mt19937 rng(11);
    std::normal_distribution<float> nd(0.f, 0.03f);
    for (size_t i = 0; i < bn; i++) {
        const double t = (double)i / 48000;
        in.pcm[2 * i] = (float)(0.3 * std::sin(2 * kPi * 700 * t)) + nd(rng);
        in.pcm[2 * i + 1] = (float)(0.3 * std::sin(2 * kPi * 1300 * t)) + nd(rng);
    }
    g.setSlot(0, in);
    StationMetadata md;
    md.stationName = "KAAL B"; md.nowPlaying = "Song B";
    g.setMetadata(md);
    const std::vector<dect2::cf32> bb = g.renderBaseband();
    // the clean decode of B: what the receiver must give back
    std::vector<float> clean;
    {
        KaalmReceiver rx(pid);
        for (size_t o = 0; o < bb.size(); o += 4096) rx.feedBaseband(bb.data() + o, std::min<size_t>(4096, bb.size() - o));
        clean = rx.takeAudio();
    }
    const std::vector<float> a = programme((double)bb.size() / kKaalFmAudioRate, false);
    const size_t frames = bb.size();
    std::vector<dect2::cf32> zt, zp;
    std::vector<float> mpx;
    {
        KaalFmModulator mt(50, true), mp(50, false);
        std::mt19937 r2(5);
        for (size_t at = 0; at < frames;) {
            const size_t b = std::min(frames - at, (size_t)(1 + r2() % 7000));
            mt.process(a.data() + 2 * at, b, zt, bb.data() + at);
            mpx.insert(mpx.end(), mt.lastMpx().begin(), mt.lastMpx().end());
            mp.process(a.data() + 2 * at, b, zp);
            at += b;
        }
    }
    CHECK(zt.size() == zp.size(), "tag output %zu vs plain %zu", zt.size(), zp.size());
    float peakIq = 0;
    for (const auto& v : zt) peakIq = std::max({peakIq, std::fabs(v.real()), std::fabs(v.imag())});
    CHECK(peakIq <= 1.0f, "the output leaves +-1: %.3f", (double)peakIq);
    const size_t from = zt.size() - kN - 4000;
    std::vector<cd> t(kN), p(kN);
    for (size_t i = 0; i < kN; i++) { t[i] = cd(zt[from + i].real(), zt[from + i].imag()); p[i] = cd(zp[from + i].real(), zp[from + i].imag()); }
    // G5: SDR++-style mono and stereo of A with the tag on
    std::vector<double> mt, dt, mp, dp;
    sdrpp(t, mt, dt);
    sdrpp(p, mp, dp);
    const size_t n = 200000, a0 = 20000;
    std::vector<double> L(kN), R(kN);
    for (size_t i = 0; i < kN; i++) { L[i] = mt[i] + dt[i]; R[i] = mt[i] - dt[i]; }
    const double sep4 = toneAt(L, a0, n, 400) - toneAt(R, a0, n, 400), sep1 = toneAt(R, a0, n, 1000) - toneAt(L, a0, n, 1000);
    const double monoDb = matchDb(mt, mp);
    std::printf("G5: SDR++-style with the tag: mono vs mono without it %.1f dB, separation 400 Hz %.1f dB, 1 kHz %.1f dB\n", monoDb, sep4, sep1);
    CHECK(monoDb >= 30 && sep4 >= 30 && sep1 >= 30, "G5: A changed by the tag");
    // G8: what the tag puts into A (the difference with and without it), to A's power
    double em = 0, ed = 0, pm = 0, pd = 0;
    for (size_t i = 2000; i + 2000 < kN; i++) { em += (mt[i] - mp[i]) * (mt[i] - mp[i]); ed += (dt[i] - dp[i]) * (dt[i] - dp[i]); pm += mp[i] * mp[i]; pd += dp[i] * dp[i]; }
    const double g8m = 10 * std::log10(em / pm + 1e-30), g8s = 10 * std::log10(ed / pd + 1e-30);
    std::printf("G8: B in A: mono %.1f dB, stereo difference %.1f dB\n", g8m, g8s);
    CHECK(g8m < -50 && g8s < -50, "G8: the tag leaks into A");
    // G7: the occupied band and the deviation
    const double inFm = power(brick(t, -kKaalFmEdgeHz, kKaalFmEdgeHz, kKaalFmRate)), inTag = power(brick(t, kKaalFmTagHz - kKaalFmTagWidthHz / 2, kKaalFmTagHz + kKaalFmTagWidthHz / 2, kKaalFmRate));
    const double outDb = 10 * std::log10(std::max(1e-30, power(t) - inFm - inTag) / power(t));
    const double tagDb = 10 * std::log10(inTag / power(p));
    float pk = 0;
    for (float v : mpx) pk = std::max(pk, std::fabs(v));
    std::printf("G7: outside +-100 kHz and the tag %.1f dB, tag %.1f dB to the FM part, peak deviation %.2f kHz\n", outDb, tagDb, pk * 75.0);
    CHECK(outDb < -40 && pk * 75.0 <= 75.75, "G7: band or deviation");
    // G6: the KAAL receiver plays B (and A) off tune, with noise
    for (const double off : {0.0, 2000.0, -2000.0}) {
        std::vector<dect2::cf32> rx(zt.size());
        std::mt19937 r3(9);
        std::normal_distribution<float> nz(0.f, 0.7f * 0.05f);   // FM carrier to noise 26.6 dB in 200 kHz; the tag 15 dB in its 18 kHz
        for (size_t i = 0; i < zt.size(); i++) rx[i] = zt[i] * std::polar(1.f, (float)(2 * kPi * off / kKaalFmRate * (double)i)) + dect2::cf32(nz(r3), nz(r3));
        KaalFmDemodulator dem;
        dem.setTag(true);
        KaalmReceiver kr(pid);
        std::vector<float> lr;
        std::vector<dect2::cf32> tb;
        for (size_t at = 0; at < rx.size(); at += 9120) {
            dem.process(rx.data() + at, std::min<size_t>(9120, rx.size() - at), lr);
            tb.clear();
            dem.takeTag(tb);
            for (size_t o = 0; o < tb.size(); o += 4096) kr.feedBaseband(tb.data() + o, std::min<size_t>(4096, tb.size() - o));
        }
        const KaalmStatus& st = kr.status();
        const std::vector<float> got = kr.takeAudio();
        const size_t seg = std::min<size_t>(got.size(), 2 * 96000);
        const double c = got.size() > 2 * 48000 ? bestCorr(clean, std::vector<float>(got.end() - (long)seg, got.end())) : 0;
        std::printf("G6 off %+.0f Hz: locked %d SNR %.1f dB, superframes %llu full %llu failed %llu, '%s' '%s', correlation with B %.4f, A stereo %d\n",
                    off, st.locked, (double)st.snrDb, (unsigned long long)st.superframes, (unsigned long long)st.slots[0].superframesFull,
                    (unsigned long long)st.slots[0].superframesFailed, kr.metadata().stationName.c_str(), kr.metadata().nowPlaying.c_str(), c, dem.stereo());
        CHECK(st.locked && st.slots[0].superframesFull >= 3 && c >= 0.9 && kr.metadata().stationName == "KAAL B" && dem.stereo(), "G6: B not received (off %.0f)", off);
    }
}

int main() {
    tagGates();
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
