// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// KAAL-FM (app/kaalapp/kaal_fm.h): ONE plain-looking FM stereo signal (+-100 kHz, RDS) with the digital services 2 and 3 hidden in its multiplex above
// 53 kHz. Gates: what a plain FM discriminator hears (mono = L + R), the deviation and the occupied band (-26 dB, equal to plain FM, no energy at
// +-125 kHz), the KAAL demodulator's stereo separation and pilot, the standard RDS (PS, RadioText, clock) at 0 and +-2 kHz off tune with noise; a
// "plain radio" check (the demodulator without the blocks hears service 1 as it hears a signal that has none); the two blocks decoded off tune with
// noise; the Transmit page's KAAL-FM run to a WAV file (T1 .. T3). `--wav file` writes 10 s of services 1 + 2 + 3 as a 1 MHz IQ WAV instead.
#include "kaal_fm.h"
#include "kaalm_tx.h"
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>
#include "dect2/dsp/fftutil.h"
#include "dect2/kaalm/generator.h"
#include "dect2/kaalm/receiver.h"
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <random>
#include <string>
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

// a KAAL-M station of the hidden blocks' profile (the new signal, as the sender makes it): its baseband and the audio a receiver gives back from it clean
struct Station { std::vector<dect2::cf32> bb; std::vector<float> clean; };
static Station station(const char* name, const char* song, double f1, double f2, unsigned seed, double seconds, float noise = 0.03f) {
    using namespace dect2::kaalm;
    const ProfileId pid = (ProfileId)kKaalFmSideProfile;
    const BroadcastProfile& sp = kaalmSignal(pid, false, 0);
    Generator g;
    if (sp.level != ProtectionLevel::Standard) g.setProfile(pid, sp.level); else g.setProfile(pid, sp.family);
    g.setSimpleCodec(true);
    SlotInput in;
    in.channels = 2; in.name = name;
    const size_t bn = (size_t)(48000 * seconds);
    in.pcm.resize(2 * bn);
    std::mt19937 rng(seed);
    std::normal_distribution<float> nd(0.f, noise);
    for (size_t i = 0; i < bn; i++) {
        const double t = (double)i / 48000;
        in.pcm[2 * i] = (float)(0.3 * std::sin(2 * kPi * f1 * t)) + nd(rng);
        in.pcm[2 * i + 1] = (float)(0.3 * std::sin(2 * kPi * f2 * t)) + nd(rng);
    }
    g.setSlot(0, in);
    StationMetadata md;
    md.stationName = name; md.nowPlaying = song;
    g.setMetadata(md);
    Station st;
    st.bb = g.renderBaseband();
    KaalmReceiver rx(pid);
    for (size_t o = 0; o < st.bb.size(); o += 4096) rx.feedBaseband(st.bb.data() + o, std::min<size_t>(4096, st.bb.size() - o));
    st.clean = rx.takeAudio();
    return st;
}
// service 1's programme through the modulator (random block sizes), with the blocks (c, d) or without them
static void air(const std::vector<float>& a, size_t frames, const Station* c, const Station* d, std::vector<dect2::cf32>& z, std::vector<float>* mpx = nullptr) {
    KaalFmModulator m(50, c ? kKaalFmSideC | kKaalFmSideD : 0);
    std::mt19937 r2(5);
    for (size_t at = 0; at < frames;) {
        const size_t b = std::min(frames - at, (size_t)(1 + r2() % 7000));
        m.process(a.data() + 2 * at, b, z, c ? c->bb.data() + at : nullptr, d ? d->bb.data() + at : nullptr);
        if (mpx) mpx->insert(mpx->end(), m.lastMpx().begin(), m.lastMpx().end());
        at += b;
    }
}
// just the two tones of the test programme (400 Hz left, 1 kHz right), nothing else: what is left after fitting them is noise
static std::vector<float> tonesOnly(double seconds) {
    const size_t n = (size_t)(seconds * kKaalFmAudioRate);
    std::vector<float> lr(2 * n);
    for (size_t i = 0; i < n; i++) { const double t = (double)i / kKaalFmAudioRate; lr[2 * i] = (float)(0.25 * std::sin(2 * kPi * 400 * t)); lr[2 * i + 1] = (float)(0.25 * std::sin(2 * kPi * 1000 * t)); }
    return lr;
}
// mean power in [lo, hi] Hz of a 456 kHz signal (Welch, 4096-point Hann pieces)
static double bandDb(const std::vector<dect2::cf32>& z, double lo, double hi) {
    const int n = 4096;
    dect2::Fft fft(n);
    std::vector<double> acc(n, 0.0);
    std::vector<dect2::cf32> f(n);
    for (size_t at = 0; at + n <= z.size(); at += n / 2) {
        for (int i = 0; i < n; i++) f[i] = z[at + i] * (float)(0.5 - 0.5 * std::cos(2 * kPi * i / n));
        fft.forward(f.data());
        for (int k = 0; k < n; k++) acc[k] += std::norm(f[k]);
    }
    double s = 0; int m = 0;
    for (int k = 0; k < n; k++) { const double hz = (k < n / 2 ? k : k - n) * (double)kKaalFmRate / n; if (hz >= lo && hz <= hi) { s += acc[k]; m++; } }
    return 10 * std::log10(s / m + 1e-30);
}
// 1 MHz int16 IQ WAV of the 456 kHz signal (windowed-sinc resampler, 125 / 57)
static bool writeWav(const char* path, const std::vector<dect2::cf32>& z) {
    const int up = 125, down = 57, half = 24;   // taps each side at 456 kHz
    const size_t n = (size_t)((double)z.size() * up / down) - 64;
    std::FILE* f = std::fopen(path, "wb");
    if (!f) return false;
    auto u32 = [&](uint32_t v) { std::fwrite(&v, 4, 1, f); };
    auto u16 = [&](uint16_t v) { std::fwrite(&v, 2, 1, f); };
    std::fwrite("RIFF", 1, 4, f); u32((uint32_t)(36 + n * 4)); std::fwrite("WAVEfmt ", 1, 8, f);
    u32(16); u16(1); u16(2); u32(1000000); u32(4000000); u16(4); u16(16);
    std::fwrite("data", 1, 4, f); u32((uint32_t)(n * 4));
    std::vector<int16_t> buf;
    buf.reserve(2 * n);
    for (size_t j = 0; j < n; j++) {
        const double x = (double)j * down / up;
        const long c = (long)std::floor(x);
        cd y = 0;
        for (long k = c - half + 1; k <= c + half; k++) {
            if (k < 0 || k >= (long)z.size()) continue;
            const double d = x - (double)k;
            const double w = 0.42 + 0.5 * std::cos(kPi * d / half) + 0.08 * std::cos(2 * kPi * d / half);
            const double sinc = std::fabs(d) < 1e-9 ? 1.0 : std::sin(kPi * d) / (kPi * d);
            y += cd(z[(size_t)k].real(), z[(size_t)k].imag()) * (sinc * w);
        }
        buf.push_back((int16_t)std::lround(std::max(-1.0, std::min(1.0, y.real())) * 32767));
        buf.push_back((int16_t)std::lround(std::max(-1.0, std::min(1.0, y.imag())) * 32767));
    }
    std::fwrite(buf.data(), 2, buf.size(), f);
    std::fclose(f);
    return true;
}

// the -26 dB occupied bandwidth of a 456 kHz signal: the span between the outermost frequencies whose power (Welch, smoothed over 8 bins = 0.9 kHz)
// is within 26 dB of the strongest
static double occBw(const std::vector<dect2::cf32>& z, double db = -26) {
    const int n = 4096;
    dect2::Fft fft(n);
    std::vector<double> acc(n, 0.0), sm(n, 0.0);
    std::vector<dect2::cf32> f(n);
    for (size_t at = 0; at + n <= z.size(); at += n / 2) {
        for (int i = 0; i < n; i++) f[i] = z[at + i] * (float)(0.5 - 0.5 * std::cos(2 * kPi * i / n));
        fft.forward(f.data());
        for (int k = 0; k < n; k++) acc[k] += std::norm(f[k]);
    }
    double peak = 0;
    for (int k = 0; k < n; k++) { double s = 0; for (int j = -4; j < 4; j++) s += acc[(k + j + n) % n]; sm[k] = s; peak = std::max(peak, s); }
    double lo = 1e9, hi = -1e9;
    for (int k = 0; k < n; k++) if (sm[k] >= peak * std::pow(10.0, db / 10)) { const double hz = (k < n / 2 ? k : k - n) * (double)kKaalFmRate / n; lo = std::min(lo, hz); hi = std::max(hi, hz); }
    return hi - lo;
}
static std::vector<dect2::cf32> withNoise(const std::vector<dect2::cf32>& z, double off, float sigma, unsigned seed) {
    std::vector<dect2::cf32> rx(z.size());
    std::mt19937 r(seed);
    std::normal_distribution<float> nz(0.f, sigma);
    for (size_t i = 0; i < z.size(); i++) rx[i] = z[i] * std::polar(1.f, (float)(2 * kPi * off / kKaalFmRate * (double)i)) + dect2::cf32(nz(r), nz(r));
    return rx;
}
// the residual after the best fit of the given tones (least squares, cos and sin of each), in dB below the fitted tones
static double toneFitDb(const std::vector<double>& x, std::initializer_list<double> hz, double fs) {
    std::vector<double> r = x;
    for (int pass = 0; pass < 3; pass++)
        for (const double f : hz) {
            double cc = 0, ss = 0, nn = 0;
            for (size_t i = 0; i < r.size(); i++) { cc += r[i] * std::cos(2 * kPi * f / fs * (double)i); ss += r[i] * std::sin(2 * kPi * f / fs * (double)i); nn += 1; }
            const double a = 2 * cc / nn, bb = 2 * ss / nn;
            for (size_t i = 0; i < r.size(); i++) r[i] -= a * std::cos(2 * kPi * f / fs * (double)i) + bb * std::sin(2 * kPi * f / fs * (double)i);
        }
    double e = 0, t = 0;
    for (size_t i = 0; i < r.size(); i++) { e += r[i] * r[i]; t += (x[i] - r[i]) * (x[i] - r[i]); }
    return 10 * std::log10(t / (e + 1e-30));
}
// both blocks of a signal decoded by the KAAL demodulator + KAAL-M receivers; the audio of each is compared with the sources
struct Decoded { bool locked[2] = {}; uint64_t full[2] = {}, failed[2] = {}; std::string name[2], song[2]; double snr[2] = {}; std::vector<float> audio[2]; std::vector<dect2::cf32> bb[2]; KaalFmText rds; bool stereo = false; std::vector<float> lr; };
static Decoded decode(const std::vector<dect2::cf32>& rx) {
    using namespace dect2::kaalm;
    const ProfileId pid = (ProfileId)kKaalFmSideProfile;
    Decoded d;
    KaalFmDemodulator dem;
    dem.setSides(kKaalFmSideC | kKaalFmSideD);
    KaalmReceiver k[2] = {KaalmReceiver(pid), KaalmReceiver(pid)};
    std::vector<dect2::cf32> tb;
    for (size_t at = 0; at < rx.size(); at += 9120) {
        dem.process(rx.data() + at, std::min<size_t>(9120, rx.size() - at), d.lr);
        for (int i = 0; i < 2; i++) {
            tb.clear();
            dem.takeSide(i ? kKaalFmSideD : kKaalFmSideC, tb);
            d.bb[i].insert(d.bb[i].end(), tb.begin(), tb.end());
            for (size_t o = 0; o < tb.size(); o += 4096) k[i].feedBaseband(tb.data() + o, std::min<size_t>(4096, tb.size() - o));
        }
    }
    for (int i = 0; i < 2; i++) {
        const KaalmStatus& st = k[i].status();
        d.locked[i] = st.locked; d.full[i] = st.slots[0].superframesFull; d.failed[i] = st.slots[0].superframesFailed; d.snr[i] = (double)st.snrDb;
        d.name[i] = k[i].metadata().stationName; d.song[i] = k[i].metadata().nowPlaying;
        d.audio[i] = k[i].takeAudio();
    }
    d.rds = dem.text(); d.stereo = dem.stereo();
    return d;
}
static double corrTail(const std::vector<float>& want, const std::vector<float>& got) {
    if (got.size() < 2 * 48000) return 0;
    const size_t seg = std::min<size_t>(got.size(), 2 * 96000), mid = (got.size() - seg) / 2 / 2 * 2;   // two seconds from the middle (the ends hold the codec's start and stop)
    return bestCorr(want, std::vector<float>(got.begin() + (long)mid, got.begin() + (long)(mid + seg)));
}

// G9 .. G12: services 2 and 3 hidden in the multiplex
static void sideGates() {
    const Station sc = station("KAAL C", "Song C", 700, 1300, 11, 8), sd = station("KAAL D", "Song D", 500, 1700, 12, 8);
    const size_t frames = std::min(sc.bb.size(), sd.bb.size());
    const std::vector<float> a = programme((double)frames / kKaalFmAudioRate, false);
    std::vector<dect2::cf32> zs, zp;
    std::vector<float> mpx;
    air(a, frames, &sc, &sd, zs, &mpx);
    air(a, frames, nullptr, nullptr, zp);
    CHECK(zs.size() == zp.size(), "output %zu vs plain %zu", zs.size(), zp.size());
    float peakIq = 0;
    for (const auto& v : zs) peakIq = std::max({peakIq, std::fabs(v.real()), std::fabs(v.imag())});
    CHECK(peakIq <= 1.0f, "the output leaves +-1: %.3f", (double)peakIq);
    const size_t from = zs.size() - kN - 4000;
    std::vector<cd> t(kN), p(kN);
    for (size_t i = 0; i < kN; i++) { t[i] = cd(zs[from + i].real(), zs[from + i].imag()); p[i] = cd(zp[from + i].real(), zp[from + i].imag()); }
    // G11: SDR++-style mono and stereo of service 1 with the blocks on, and what they put into it
    std::vector<double> mt, dt, mp, dp;
    sdrpp(t, mt, dt);
    sdrpp(p, mp, dp);
    const size_t n = 200000, a0 = 20000;
    std::vector<double> L(kN), R(kN);
    for (size_t i = 0; i < kN; i++) { L[i] = mt[i] + dt[i]; R[i] = mt[i] - dt[i]; }
    const double sep4 = toneAt(L, a0, n, 400) - toneAt(R, a0, n, 400), sep1 = toneAt(R, a0, n, 1000) - toneAt(L, a0, n, 1000);
    const double monoDb = matchDb(mt, mp);
    double em = 0, ed = 0, pm = 0, pd = 0;
    for (size_t i = 2000; i + 2000 < kN; i++) { em += (mt[i] - mp[i]) * (mt[i] - mp[i]); ed += (dt[i] - dp[i]) * (dt[i] - dp[i]); pm += mp[i] * mp[i]; pd += dp[i] * dp[i]; }
    const double lm = 10 * std::log10(em / pm + 1e-30), ls = 10 * std::log10(ed / pd + 1e-30);
    std::printf("G11: SDR++-style with the blocks: mono vs without %.1f dB, separation 400 Hz %.1f dB, 1 kHz %.1f dB; blocks in service 1: mono %.1f dB, stereo difference %.1f dB\n",
                monoDb, sep4, sep1, lm, ls);
    CHECK(monoDb >= 40 && sep4 >= 30 && sep1 >= 30 && lm < -40 && ls < -40, "G11: service 1 changed by the blocks");
    // G12: the occupied band (-26 dB) equal to plain FM, nothing at +-125 kHz, the deviation
    const double bwS = occBw(zs), bwP = occBw(zp);
    const double e125s = 0.5 * (bandDb(zs, 115000, 135000) + bandDb(zs, -135000, -115000)), e125p = 0.5 * (bandDb(zp, 115000, 135000) + bandDb(zp, -135000, -115000));
    const double outDb = 10 * std::log10(std::max(1e-30, power(t) - power(brick(t, -kKaalFmEdgeHz, kKaalFmEdgeHz, kKaalFmRate))) / power(t));
    float pk = 0;
    for (float v : mpx) pk = std::max(pk, std::fabs(v));
    std::printf("G12: occupied -26 dB %.1f kHz with the blocks, %.1f kHz without; density at +-125 kHz %.1f vs %.1f dB; outside +-100 kHz %.1f dB; peak deviation %.2f kHz\n",
                bwS / 1000, bwP / 1000, e125s, e125p, outDb, pk * 75.0);
    // The edge is a row of single FM sidebands: 0.2 dB of level moves the -26 dB width of one and the same signal by 2.3 kHz (and the sound coder's
    // rounding differs between systems), so the band is compared in level: the edge lies where plain FM is within 1 dB of -26 dB.
    CHECK(bwS >= occBw(zp, -25) && bwS <= occBw(zp, -27), "G12: the occupied band differs from plain FM by more than 1 dB (%.1f kHz, plain FM %.1f to %.1f)", bwS / 1000, occBw(zp, -25) / 1000, occBw(zp, -27) / 1000);
    CHECK(e125s <= e125p + 8.0 && e125s <= -60, "G12: energy at +-125 kHz");   // the blocks add FM sidebands of their own: +7 dB of a floor at -65 dB
    CHECK(outDb < -40 && pk * 75.0 <= 75.75, "G12: band or deviation");
    // P: a plain radio (the demodulator without the blocks): service 1 as clean as when the signal has none
    {
        const std::vector<float> tn = tonesOnly((double)frames / kKaalFmAudioRate);
        std::vector<dect2::cf32> z1, z0;
        air(tn, frames, &sc, &sd, z1);
        air(tn, frames, nullptr, nullptr, z0);
        double snrL[2], snrR[2], sepA[2], sepB[2];
        for (int w = 0; w < 2; w++) {
            const std::vector<dect2::cf32> rx = withNoise(w ? z0 : z1, 0, 0.7f * 0.03f, 7);
            KaalFmDemodulator dem;
            std::vector<float> lr;
            for (size_t at = 0; at < rx.size(); at += 9120) dem.process(rx.data() + at, std::min<size_t>(9120, rx.size() - at), lr);
            const size_t m = 2 * 48000, s0 = lr.size() / 2 - m - 2000;
            std::vector<double> l(m), r(m);
            for (size_t i = 0; i < m; i++) { l[i] = lr[2 * (s0 + i)]; r[i] = lr[2 * (s0 + i) + 1]; }
            snrL[w] = toneFitDb(l, {400, 1000}, 48000); snrR[w] = toneFitDb(r, {400, 1000}, 48000);
            sepA[w] = toneDb(lr, s0, m, 0, 400) - toneDb(lr, s0, m, 1, 400); sepB[w] = toneDb(lr, s0, m, 1, 1000) - toneDb(lr, s0, m, 0, 1000);
            CHECK(dem.stereo(), "P: no stereo (%d)", w);
        }
        std::printf("P: plain radio, with the blocks vs without: SNR L %.1f / %.1f dB, R %.1f / %.1f dB, separation %.1f / %.1f dB (400 Hz), %.1f / %.1f dB (1 kHz)\n",
                    snrL[0], snrL[1], snrR[0], snrR[1], sepA[0], sepA[1], sepB[0], sepB[1]);
        CHECK(std::fabs(snrL[0] - snrL[1]) <= 1 && std::fabs(snrR[0] - snrR[1]) <= 1 && std::fabs(sepA[0] - sepA[1]) <= 1 && std::fabs(sepB[0] - sepB[1]) <= 1,
              "P: a plain radio hears service 1 differently with the blocks on air");
    }
    // G9: the KAAL receiver plays services 2 and 3 (and 1) off tune, with noise
    for (const double off : {0.0, 2000.0, -2000.0}) {
        const Decoded d = decode(withNoise(zs, off, 0.7f * 0.02f, 9));   // FM carrier to noise 36.6 dB in 200 kHz
        for (int i = 0; i < 2; i++) {
            const Station& want = i ? sd : sc;
            const Station& other = i ? sc : sd;
            const char* nm = i ? "KAAL D" : "KAAL C";
            const double c = corrTail(want.clean, d.audio[i]), x = d.audio[i].size() > 2 * 48000 ? corrTail(other.clean, d.audio[i]) : 1;
            std::printf("G9 %c off %+.0f Hz: locked %d SNR %.1f dB, superframes full %llu failed %llu, '%s' '%s', correlation %.4f (with the other %.2f), service 1 stereo %d\n",
                        nm[5], off, d.locked[i], d.snr[i], (unsigned long long)d.full[i], (unsigned long long)d.failed[i], d.name[i].c_str(), d.song[i].c_str(), c, x, d.stereo);
            CHECK(d.locked[i] && d.full[i] >= 3 && d.failed[i] == 0 && c >= 0.95 && x < 0.5 && d.name[i] == nm && d.stereo, "G9: %s not received (off %.0f)", nm, off);
        }
    }
    // G13: the margin the block level buys: FM carrier to noise 29.0 dB on the G9 scale (36.6 dB at sigma 0.7 * 0.02), both hidden services must decode
    // (at the earlier, lower block level 30.0 / 31.5 dB were their limits)
    {
        const double cnr = 29.0;
        const Decoded d = decode(withNoise(zs, 0, (float)(0.7 * 0.02 * std::pow(10.0, (36.6 - cnr) / 20)), 9));
        for (int i = 0; i < 2; i++) {
            const double n = (double)(d.full[i] + d.failed[i]), loss = n > 0 ? 100.0 * (double)d.failed[i] / n : 100.0;
            std::printf("G13 %c at CNR %.1f dB: locked %d, superframes full %llu failed %llu, loss %.1f %%, SNR %.1f dB\n", "CD"[i], cnr, d.locked[i], (unsigned long long)d.full[i], (unsigned long long)d.failed[i], loss, d.snr[i]);
            CHECK(d.locked[i] && d.full[i] >= 3 && loss <= 1.0, "G13: %c loses %.1f %% at CNR %.1f dB", "CD"[i], loss, cnr);
        }
    }
    // G14: loud programme with the blocks on: the multiplex stays within the deviation
    {
        const std::vector<float> loudIn = programme((double)frames / kKaalFmAudioRate, true);
        std::vector<dect2::cf32> zl;
        std::vector<float> mpxL;
        air(loudIn, frames, &sc, &sd, zl, &mpxL);
        float pk = 0;
        for (float v : mpxL) pk = std::max(pk, std::fabs(v));
        std::printf("G14: loud programme with the blocks: peak deviation %.2f kHz\n", pk * 75.0);
        CHECK(pk * 75.0 <= 75.0, "G14: deviation %.2f kHz over 75", pk * 75.0);
    }
}

// ---- the Transmit page's KAAL-FM: KaalmTxController with kind KaalFm to a WAV file ----
class Tone2 : public IAudioSource {
public:
    Tone2(double a, double b) : a_(a), b_(b) {}
    size_t read(float* x, size_t frames) override {
        for (size_t i = 0; i < frames; i++, n_++) { const double t = (double)n_ / 48000; x[2 * i] = (float)(0.3 * std::sin(2 * kPi * a_ * t)); x[2 * i + 1] = (float)(0.3 * std::sin(2 * kPi * b_ * t)); }
        return frames;
    }
    int sampleRate() const override { return 48000; }
    int channels() const override { return 2; }
private:
    double a_, b_;
    uint64_t n_ = 0;
};
// runs the controller to a WAV file; the file's IQ back (empty when the format is wrong)
static std::vector<dect2::cf32> txWav(bool sides, double seconds) {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("kaalfm_test_" + std::to_string((long)std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(dir);
    const std::string path = (dir / "out.wav").string();
    KaalmTxConfig c;
    c.kind = TxKind::KaalFm;
    c.slot[0].source = std::make_shared<Tone2>(400, 1000); c.slot[0].name = "KAAL A"; c.slot[0].nowPlayingFn = [] { return std::string("Song A"); };
    if (sides) {
        c.slot[1].source = std::make_shared<Tone2>(700, 1300); c.slot[1].name = "KAAL C"; c.slot[1].callsign = "CC1";
        c.slot[2].source = std::make_shared<Tone2>(500, 1700); c.slot[2].name = "KAAL D"; c.slot[2].callsign = "DD1";
    }
    c.toWav = true; c.wavPath = path; c.seconds = seconds; c.segmentSuperframes = 2; c.level = 1.f;
    KaalmTxController tx;
    std::string err;
    CHECK(tx.start(c, err), "start: %s", err.c_str());
    for (int i = 0; i < 6000 && tx.running(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    tx.stop();
    std::ifstream f(path, std::ios::binary);
    std::vector<char> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    f.close();   // Windows will not delete a folder with an open file in it
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    uint16_t ch = 0; uint32_t rate = 0, data = 0;
    if (b.size() >= 44) { std::memcpy(&ch, &b[22], 2); std::memcpy(&rate, &b[24], 4); std::memcpy(&data, &b[40], 4); }
    const double len = data / 4.0 / rate;
    std::printf("T1 WAV (%s): %u channels, %u Hz, %.2f s, occupied %.0f Hz %s\n", sides ? "services 1 2 3" : "service 1 only", ch, rate, len, tx.occupiedHz(), tx.lastError().c_str());
    CHECK(ch == 2 && rate == (uint32_t)kKaalFmRate && std::fabs(len - seconds) < 0.01 && b.size() == 44 + (size_t)data, "T1: WAV format or length");
    CHECK(std::fabs(tx.occupiedHz() - 2 * kKaalFmEdgeHz) < 1, "T1: occupied width");
    std::vector<dect2::cf32> z;
    if (ch != 2 || b.size() < 44 + (size_t)data) return z;
    const int16_t* s = reinterpret_cast<const int16_t*>(b.data() + 44);
    for (size_t i = 0; i < data / 4; i++) z.push_back(dect2::cf32(s[2 * i] / 32767.f, s[2 * i + 1] / 32767.f));
    return z;
}
static std::vector<float> refTone(double hz, size_t frames) {
    std::vector<float> r(2 * frames, 0.f);
    for (size_t i = 0; i < frames; i++) r[2 * i] = (float)std::sin(2 * kPi * hz * (double)i / 48000);
    return r;
}
static void txGates() {
    // T1: services 1, 2 and 3 from the WAV file the Transmit page writes (the same sender: KAVA 16 kbit/s sound in the blocks)
    const std::vector<dect2::cf32> z = txWav(true, 10.0);
    const Decoded d = decode(z);
    const Station ref[2] = {station("KAAL C", "", 700, 1300, 1, 10.5, 0.f), station("KAAL D", "", 500, 1700, 2, 10.5, 0.f)};
    const std::vector<float>& lr = d.lr;
    std::vector<double> mono;
    for (size_t i = lr.size() / 2 > 3 * 48000 ? lr.size() / 2 - 2 * 48000 : 0; i < lr.size() / 2 - 48000 / 2; i++) mono.push_back(0.5 * (lr[2 * i] + lr[2 * i + 1]));
    const double aDb = mono.size() > 48000 ? toneFitDb(mono, {400, 1000}, 48000) : 0;
    const size_t nn = 48000, a = lr.size() / 2 - nn - 2000;
    const double lL = toneDb(lr, a, nn, 0, 400), lR = toneDb(lr, a, nn, 0, 1000), rL = toneDb(lr, a, nn, 1, 400), rR = toneDb(lr, a, nn, 1, 1000);
    std::printf("T1 service 1: mono vs the source tones %.1f dB, stereo %d, separation 400 Hz %.1f dB, 1 kHz %.1f dB, RDS PS '%s' RT '%s'\n", aDb, d.stereo, lL - rL, rR - lR, d.rds.ps.c_str(), d.rds.radioText.c_str());
    CHECK(aDb >= 30 && d.stereo && lL - rL > 30 && rR - lR > 30 && d.rds.ps == "KAAL A  " && d.rds.radioText == "Song A", "T1: service 1");
    for (int i = 0; i < 2; i++) {
        const char* nm = i ? "KAAL D" : "KAAL C";
        const double c = corrTail(ref[i].clean, d.audio[i]), x = corrTail(ref[1 - i].clean, d.audio[i]);   // the KAVA decode of the tones that were sent (codec delay is found by the correlation)
        std::printf("T1 service %d: locked %d SNR %.1f dB, superframes full %llu failed %llu, name '%s' song '%s', %zu samples, correlation with its tone %.3f (other %.3f)\n", i + 2, d.locked[i], d.snr[i],
                    (unsigned long long)d.full[i], (unsigned long long)d.failed[i], d.name[i].c_str(), d.song[i].c_str(), d.audio[i].size() / 2, c, x);
        CHECK(d.locked[i] && d.full[i] >= 3 && d.failed[i] == 0 && d.name[i] == nm && c >= 0.9 && x < 0.5, "T1: %s", nm);
    }
    // T2: the whole signal looks like plain FM: the same occupied band (-26 dB) and nothing more at +-125 kHz than a sender with no blocks
    const std::vector<dect2::cf32> z2 = txWav(false, 4.0);
    if (!z2.empty()) {
        const double bw1 = occBw(z), bw0 = occBw(z2);
        const double h1 = 0.5 * (bandDb(z, 115000, 135000) + bandDb(z, -135000, -115000)), h0 = 0.5 * (bandDb(z2, 115000, 135000) + bandDb(z2, -135000, -115000));
        std::printf("T2: occupied -26 dB %.1f kHz with three services, %.1f kHz FM only; density at +-125 kHz %.1f vs %.1f dB\n", bw1 / 1000, bw0 / 1000, h1, h0);
        CHECK(bw1 <= 110000 && h1 <= h0 + 6.0 && h1 <= -30, "T2: not plain FM");   // two quiet tones: the blocks widen it (real programme: G12, equal width)
    }
    // T3: no letters in the blocks: the power of each part of C's band stays level over time (an imprint dips columns by 2.5 dB for seconds)
    {
        const int n = 1024, cols = 8;
        dect2::Fft fft(n);
        std::vector<dect2::cf32> f(n);
        std::vector<std::vector<double>> colDb(cols);
        const size_t win = 48000 / 4;   // 0.25 s
        for (size_t at = 48000; at + win <= d.bb[0].size() - 48000; at += win) {
            std::vector<double> acc(n, 0.0);
            for (size_t o = at; o + n <= at + win; o += n / 2) {
                for (int i = 0; i < n; i++) f[i] = d.bb[0][o + i] * (float)(0.5 - 0.5 * std::cos(2 * kPi * i / n));
                fft.forward(f.data());
                for (int k = 0; k < n; k++) acc[k] += std::norm(f[k]);
            }
            for (int c = 0; c < cols; c++) {   // columns across the block's middle 14 kHz
                const double lo = -7000 + 14000.0 * c / cols, hi = lo + 14000.0 / cols;
                double s = 0;
                for (int k = 0; k < n; k++) { const double hz = (k < n / 2 ? k : k - n) * 48000.0 / n; if (hz >= lo && hz < hi) s += acc[k]; }
                colDb[c].push_back(10 * std::log10(s + 1e-30));
            }
        }
        double worst = 0;
        for (const auto& v : colDb) if (!v.empty()) {
            double mean = 0;
            for (double d : v) mean += d;
            mean /= (double)v.size();
            for (double d : v) worst = std::max(worst, mean - d);
        }
        std::printf("T3: deepest dip of a column of C's band below its mean over %zu windows: %.2f dB (letters: about 2.5)\n", colDb[0].size(), worst);
        CHECK(!colDb[0].empty() && worst < 1.2, "T3: C's band has dips (letters?)");
    }
}

// the owner's SDR++ file: 10 s of services 1 + 2 + 3, 1 MHz int16 IQ
static int wavOnly(const char* path) {
    const Station sc = station("KAAL C", "Song C", 700, 1300, 11, 10.5), sd = station("KAAL D", "Song D", 500, 1700, 12, 10.5);
    const size_t frames = std::min<size_t>(10 * kKaalFmAudioRate + 2000, std::min(sc.bb.size(), sd.bb.size()));
    std::vector<dect2::cf32> zs;
    air(programme((double)frames / kKaalFmAudioRate, false), frames, &sc, &sd, zs);
    const bool ok = writeWav(path, zs);
    std::printf("%s %s (%.1f s)\n", ok ? "wrote" : "could not write", path, (double)zs.size() / kKaalFmRate);
    return ok ? 0 : 1;
}

static int widthOnly() {
    const Station sc = station("KAAL C", "Song C", 700, 1300, 11, 8);
    const int n = 2048; dect2::Fft fft(n); std::vector<double> acc(n, 0.0); std::vector<dect2::cf32> f(n);
    for (size_t at = 48000; at + n <= sc.bb.size(); at += n / 2) { for (int i = 0; i < n; i++) f[i] = sc.bb[at + i] * (float)(0.5 - 0.5 * std::cos(2 * kPi * i / n)); fft.forward(f.data()); for (int k = 0; k < n; k++) acc[k] += std::norm(f[k]); }
    double tot = 0, pk = 0; for (double v : acc) { tot += v; pk = std::max(pk, v); }
    for (const double th : {3.0, 10.0, 20.0, 26.0, 30.0}) { double lo = 0, hi = 0; for (int k = 0; k < n; k++) { const double hz = (k < n / 2 ? k : k - n) * 48000.0 / n; if (10 * std::log10(acc[k] / pk + 1e-30) > -th) { lo = std::min(lo, hz); hi = std::max(hi, hz); } } std::printf("width: -%.0f dB of peak: %.0f .. %.0f Hz\n", th, lo, hi); }
    double c = 0, run = 0; for (int k = 0; k < n; k++) { const double hz = (k < n / 2 ? k : k - n) * 48000.0 / n; (void)hz; }
    for (const double fr : {0.9, 0.99, 0.999}) { std::vector<std::pair<double,double>> v; for (int k = 0; k < n; k++) v.push_back({std::fabs((k < n / 2 ? k : k - n) * 48000.0 / n), acc[k]}); std::sort(v.begin(), v.end()); run = 0; for (auto& p : v) { run += p.second; if (run >= fr * tot) { std::printf("width: %.1f %% power within +-%.0f Hz\n", fr * 100, p.first); break; } } }
    (void)c; return 0;
}

// KAALFM threshold sweep (--thresh [SECONDS=40]): what FM carrier-to-noise each hidden block needs, and where service 1 stops being stereo.
// CNR as in G9 (36.6 dB at sigma 0.7 * 0.02). Per step: both blocks' superframes decoded / lost, receiver SNR; service 1: stereo flag and SNR of two tones.
static int threshOnly(double secs, double top, double bottom) {
    const Station sc = station("KAAL C", "Song C", 700, 1300, 11, secs), sd = station("KAAL D", "Song D", 500, 1700, 12, secs);
    const size_t frames = std::min(sc.bb.size(), sd.bb.size());
    const double s = (double)frames / kKaalFmAudioRate;
    std::vector<dect2::cf32> zs, zt;
    air(programme(s, false), frames, &sc, &sd, zs);
    air(tonesOnly(s), frames, &sc, &sd, zt);
    std::printf("THRESH %.0f s, blocks at %.0f / %.0f kHz\n", s, kKaalFmBlockHz[0] / 1000, kKaalFmBlockHz[1] / 1000);
    for (double cnr = top; cnr >= bottom - 0.1; cnr -= 1.5) {
        const float sigma = (float)(0.7 * 0.02 * std::pow(10.0, (36.6 - cnr) / 20));
        const Decoded d = cnr >= 17 ? decode(withNoise(zs, 0, sigma, 9)) : Decoded();
        const Decoded a = decode(withNoise(zt, 0, sigma, 9));
        const size_t m = 2 * 48000, s0 = a.lr.size() / 2 - m - 2000;
        std::vector<double> l(m);
        for (size_t i = 0; i < m; i++) l[i] = a.lr[2 * (s0 + i)];
        std::printf("CNR %.1f:", cnr);
        for (int i = 0; i < 2; i++) {
            const unsigned long long n = d.full[i] + d.failed[i];
            std::printf("  %c locked %d full %llu failed %llu loss %.1f%% snr %.1f |", "CD"[i], d.locked[i], (unsigned long long)d.full[i], (unsigned long long)d.failed[i], n ? 100.0 * (double)d.failed[i] / (double)n : 100.0, d.snr[i]);
        }
        std::printf("  service 1: stereo %d, L tones %.1f dB\n", a.stereo, toneFitDb(l, {400, 1000}, 48000));
        std::fflush(stdout);
    }
    return 0;
}

int main(int argc, char** argv) {
    if (argc >= 2 && std::string(argv[1]) == "--thresh") return threshOnly(argc > 2 ? atof(argv[2]) : 40, argc > 3 ? atof(argv[3]) : 42, argc > 4 ? atof(argv[4]) : 6);
    if (argc == 2 && std::string(argv[1]) == "--width") return widthOnly();
    if (argc == 3 && std::string(argv[1]) == "--wav") return wavOnly(argv[2]);
    sideGates();
    txGates();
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
