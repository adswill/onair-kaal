// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KAAL-FM (app/kaalapp/kaal_fm.h): what a plain FM discriminator hears (mono = L + R), the deviation and occupied band, the KAAL demodulator's
// stereo separation and pilot, and the standard RDS (PS, RadioText, clock) at 0 and +-2 kHz off tune with noise; the sideband services C and D
// (decoded off tune with noise, their stairs, A untouched, the band); the Transmit page's KAAL-FM run to a WAV file (T1 .. T3). `--wav file` writes 10 s of A + C + D as a 1 MHz IQ WAV instead.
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

// a KAAL-M station of the sideband profile: its baseband and the audio a receiver gives back from it clean
struct Station { std::vector<dect2::cf32> bb; std::vector<float> clean; };
static Station station(const char* name, const char* song, double f1, double f2, unsigned seed, double seconds) {
    using namespace dect2::kaalm;
    const ProfileId pid = (ProfileId)kKaalFmSideProfile;
    Generator g;
    g.setProfile(pid);
    SlotInput in;
    in.channels = 2; in.name = name;
    const size_t bn = (size_t)(48000 * seconds);
    in.pcm.resize(2 * bn);
    std::mt19937 rng(seed);
    std::normal_distribution<float> nd(0.f, 0.03f);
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
// A + C + D through the modulator (random block sizes); also A alone, and the MPX
static void airC_D(const Station& c, const Station& d, size_t frames, std::vector<dect2::cf32>& zs, std::vector<dect2::cf32>* zp, std::vector<float>* mpx) {
    const std::vector<float> a = programme((double)frames / kKaalFmAudioRate, false);
    KaalFmModulator ms(50, kKaalFmSideC | kKaalFmSideD), mp(50, 0);
    std::mt19937 r2(5);
    for (size_t at = 0; at < frames;) {
        const size_t b = std::min(frames - at, (size_t)(1 + r2() % 7000));
        ms.process(a.data() + 2 * at, b, zs, c.bb.data() + at, d.bb.data() + at);
        if (mpx) mpx->insert(mpx->end(), ms.lastMpx().begin(), ms.lastMpx().end());
        if (zp) mp.process(a.data() + 2 * at, b, *zp);
        at += b;
    }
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

// G9 .. G12: services C (left) and D (right) beside the FM signal
static void sideGates() {
    using namespace dect2::kaalm;
    const ProfileId pid = (ProfileId)kKaalFmSideProfile;
    const Station sc = station("KAAL C", "Song C", 700, 1300, 11, 8), sd = station("KAAL D", "Song D", 500, 1700, 12, 8);
    const size_t frames = std::min(sc.bb.size(), sd.bb.size());
    std::vector<dect2::cf32> zs, zp;
    std::vector<float> mpx;
    airC_D(sc, sd, frames, zs, &zp, &mpx);
    CHECK(zs.size() == zp.size(), "sideband output %zu vs plain %zu", zs.size(), zp.size());
    float peakIq = 0;
    for (const auto& v : zs) peakIq = std::max({peakIq, std::fabs(v.real()), std::fabs(v.imag())});
    CHECK(peakIq <= 1.0f, "the output leaves +-1: %.3f", (double)peakIq);
    const size_t from = zs.size() - kN - 4000;
    std::vector<cd> t(kN), p(kN);
    for (size_t i = 0; i < kN; i++) { t[i] = cd(zs[from + i].real(), zs[from + i].imag()); p[i] = cd(zp[from + i].real(), zp[from + i].imag()); }
    // G11: SDR++-style mono and stereo of A with C and D on, and what they put into A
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
    std::printf("G11: SDR++-style with C and D: mono vs without %.1f dB, separation 400 Hz %.1f dB, 1 kHz %.1f dB; C+D in A: mono %.1f dB, stereo difference %.1f dB\n",
                monoDb, sep4, sep1, lm, ls);
    CHECK(monoDb >= 60 && sep4 >= 30 && sep1 >= 30 && lm < -50 && ls < -50, "G11: A changed by C and D");
    // G12: the occupied band and the deviation
    const double h = kKaalFmSideWidthHz / 2;
    const double inFm = power(brick(t, -kKaalFmEdgeHz, kKaalFmEdgeHz, kKaalFmRate));
    const double inC = power(brick(t, -kKaalFmSideHz - h, -kKaalFmSideHz + h, kKaalFmRate)), inD = power(brick(t, kKaalFmSideHz - h, kKaalFmSideHz + h, kKaalFmRate));
    const double outDb = 10 * std::log10(std::max(1e-30, power(t) - inFm - inC - inD) / power(t));
    float pk = 0;
    for (float v : mpx) pk = std::max(pk, std::fabs(v));
    std::printf("G12: outside +-100 kHz and the two blocks %.1f dB, C %.1f dB and D %.1f dB to the FM part, peak deviation %.2f kHz, peak IQ %.3f\n",
                outDb, 10 * std::log10(inC / power(p)), 10 * std::log10(inD / power(p)), pk * 75.0, (double)peakIq);
    CHECK(outDb < -40 && pk * 75.0 <= 75.75, "G12: band or deviation");
    // G10: the three stairs of each block, brightest next to the FM signal (design: inner - middle 5 dB, middle - outer 5 dB), C mirrored
    std::vector<dect2::cf32> a(zs.begin() + 48000, zs.end() - 48000);
    for (const int s : {-1, 1}) {
        const double f0 = s * kKaalFmSideHz;
        auto zone = [&](double lo, double hi) { return s > 0 ? bandDb(a, f0 + lo, f0 + hi) : bandDb(a, f0 - hi, f0 - lo); };   // offsets outwards
        const double inner = zone(-8000, -4000), mid = zone(-2000, 2000), outer = zone(4000, 8000);
        std::printf("G10 %s: stairs inner - middle %.2f dB, middle - outer %.2f dB (design %.2f / %.2f)\n", s < 0 ? "C (left)" : "D (right)", inner - mid, mid - outer,
                    kKaalFmStairDb, kKaalFmStairDb);
        CHECK(std::fabs(inner - mid - kKaalFmStairDb) <= 1 && std::fabs(mid - outer - kKaalFmStairDb) <= 1, "G10: stairs of %s", s < 0 ? "C" : "D");
    }
    // G9: the KAAL receiver plays C and D (and A) off tune, with noise
    for (const double off : {0.0, 2000.0, -2000.0}) {
        std::vector<dect2::cf32> rx(zs.size());
        std::mt19937 r3(9);
        std::normal_distribution<float> nz(0.f, 0.7f * 0.05f);   // FM carrier to noise 26.6 dB in 200 kHz; each block about 15 dB in its 18 kHz
        for (size_t i = 0; i < zs.size(); i++) rx[i] = zs[i] * std::polar(1.f, (float)(2 * kPi * off / kKaalFmRate * (double)i)) + dect2::cf32(nz(r3), nz(r3));
        KaalFmDemodulator dem;
        dem.setSides(kKaalFmSideC | kKaalFmSideD);
        KaalmReceiver kc(pid), kd(pid);
        std::vector<float> lr;
        std::vector<dect2::cf32> tb;
        for (size_t at = 0; at < rx.size(); at += 9120) {
            dem.process(rx.data() + at, std::min<size_t>(9120, rx.size() - at), lr);
            for (const unsigned sv : {(unsigned)kKaalFmSideC, (unsigned)kKaalFmSideD}) {
                tb.clear();
                dem.takeSide(sv, tb);
                KaalmReceiver& kr = sv == kKaalFmSideC ? kc : kd;
                for (size_t o = 0; o < tb.size(); o += 4096) kr.feedBaseband(tb.data() + o, std::min<size_t>(4096, tb.size() - o));
            }
        }
        for (const unsigned sv : {(unsigned)kKaalFmSideC, (unsigned)kKaalFmSideD}) {
            KaalmReceiver& kr = sv == kKaalFmSideC ? kc : kd;
            const Station& want = sv == kKaalFmSideC ? sc : sd;
            const Station& other = sv == kKaalFmSideC ? sd : sc;
            const KaalmStatus& st = kr.status();
            const std::vector<float> got = kr.takeAudio();
            const size_t seg = std::min<size_t>(got.size(), 2 * 96000);
            const std::vector<float> tail(got.end() - (long)seg, got.end());
            const double c = got.size() > 2 * 48000 ? bestCorr(want.clean, tail) : 0, x = got.size() > 2 * 48000 ? bestCorr(other.clean, tail) : 1;
            const char* nm = sv == kKaalFmSideC ? "KAAL C" : "KAAL D";
            std::printf("G9 %c off %+.0f Hz: locked %d SNR %.1f dB, superframes %llu full %llu failed %llu, '%s' '%s', correlation %.4f (with the other %.2f), A stereo %d\n",
                        nm[5], off, st.locked, (double)st.snrDb, (unsigned long long)st.superframes, (unsigned long long)st.slots[0].superframesFull,
                        (unsigned long long)st.slots[0].superframesFailed, kr.metadata().stationName.c_str(), kr.metadata().nowPlaying.c_str(), c, x, dem.stereo());
            CHECK(st.locked && st.slots[0].superframesFull >= 3 && st.slots[0].superframesFailed == 0 && c >= 0.99 && x < 0.5 &&
                  kr.metadata().stationName == nm && dem.stereo(), "G9: %s not received (off %.0f)", nm, off);
        }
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
    std::printf("T1 WAV (%s): %u channels, %u Hz, %.2f s, occupied %.0f Hz %s\n", sides ? "A C D" : "A only", ch, rate, len, tx.occupiedHz(), tx.lastError().c_str());
    CHECK(ch == 2 && rate == (uint32_t)kKaalFmRate && std::fabs(len - seconds) < 0.01 && b.size() == 44 + (size_t)data, "T1: WAV format or length");
    CHECK(std::fabs(tx.occupiedHz() - (sides ? 2 * (kKaalFmSideHz + kKaalFmSideWidthHz / 2) : 2 * kKaalFmEdgeHz)) < 1, "T1: occupied width");
    std::vector<dect2::cf32> z;
    if (ch != 2 || b.size() < 44 + (size_t)data) return z;
    const int16_t* s = reinterpret_cast<const int16_t*>(b.data() + 44);
    for (size_t i = 0; i < data / 4; i++) z.push_back(dect2::cf32(s[2 * i] / 32767.f, s[2 * i + 1] / 32767.f));
    return z;
}
// the residual after the best fit of the given tones (least squares, cos and sin of each), in dB below the fitted tones
static double toneFitDb(const std::vector<double>& x, std::initializer_list<double> hz, double fs) {
    std::vector<double> r = x;
    double tone = 0;
    for (int pass = 0; pass < 3; pass++)
        for (const double f : hz) {
            double cc = 0, ss = 0, nn = 0;
            for (size_t i = 0; i < r.size(); i++) { cc += r[i] * std::cos(2 * kPi * f / fs * (double)i); ss += r[i] * std::sin(2 * kPi * f / fs * (double)i); nn += 1; }
            const double a = 2 * cc / nn, bb = 2 * ss / nn;
            for (size_t i = 0; i < r.size(); i++) r[i] -= a * std::cos(2 * kPi * f / fs * (double)i) + bb * std::sin(2 * kPi * f / fs * (double)i);
        }
    double e = 0, t = 0;
    for (size_t i = 0; i < r.size(); i++) { e += r[i] * r[i]; t += (x[i] - r[i]) * (x[i] - r[i]); }
    (void)tone;
    return 10 * std::log10(t / (e + 1e-30));
}
static void txGates() {
    using namespace dect2::kaalm;
    const ProfileId pid = (ProfileId)kKaalFmSideProfile;
    // T1: A, C and D from the WAV file
    const std::vector<dect2::cf32> z = txWav(true, 8.0);
    KaalFmDemodulator dem;
    dem.setSides(kKaalFmSideC | kKaalFmSideD);
    KaalmReceiver kc(pid), kd(pid);
    std::vector<float> lr;
    std::vector<dect2::cf32> tb, bbC;
    for (size_t at = 0; at < z.size(); at += 9120) {
        dem.process(z.data() + at, std::min<size_t>(9120, z.size() - at), lr);
        for (const unsigned sv : {(unsigned)kKaalFmSideC, (unsigned)kKaalFmSideD}) {
            tb.clear();
            dem.takeSide(sv, tb);
            if (sv == kKaalFmSideC) bbC.insert(bbC.end(), tb.begin(), tb.end());
            KaalmReceiver& kr = sv == kKaalFmSideC ? kc : kd;
            for (size_t o = 0; o < tb.size(); o += 4096) kr.feedBaseband(tb.data() + o, std::min<size_t>(4096, tb.size() - o));
        }
    }
    std::vector<double> mono;
    for (size_t i = lr.size() / 2 > 3 * 48000 ? lr.size() / 2 - 2 * 48000 : 0; i < lr.size() / 2 - 48000 / 2; i++) mono.push_back(0.5 * (lr[2 * i] + lr[2 * i + 1]));
    const double aDb = mono.size() > 48000 ? toneFitDb(mono, {400, 1000}, 48000) : 0;
    const KaalFmText got = dem.text();
    std::printf("T1 A: mono vs the source tones %.1f dB, stereo %d, RDS PS '%s' RT '%s'\n", aDb, dem.stereo(), got.ps.c_str(), got.radioText.c_str());
    CHECK(aDb >= 30 && got.ps == "KAAL A  " && got.radioText == "Song A", "T1: service A");
    for (const unsigned sv : {(unsigned)kKaalFmSideC, (unsigned)kKaalFmSideD}) {
        KaalmReceiver& kr = sv == kKaalFmSideC ? kc : kd;
        const char* nm = sv == kKaalFmSideC ? "KAAL C" : "KAAL D";
        const KaalmStatus& st = kr.status();
        std::printf("T1 %c: locked %d SNR %.1f dB, superframes full %llu failed %llu, name '%s' callsign '%s'\n", nm[5], st.locked, (double)st.snrDb,
                    (unsigned long long)st.slots[0].superframesFull, (unsigned long long)st.slots[0].superframesFailed, kr.metadata().stationName.c_str(), kr.metadata().callsign.c_str());
        CHECK(st.locked && st.slots[0].superframesFull >= 3 && st.slots[0].superframesFailed == 0 && kr.metadata().stationName == nm, "T1: %s", nm);
    }
    // T3: no letters in the blocks: the power of each part of C's band stays level over time (an imprint dips columns by 2.5 dB for seconds)
    {
        const int n = 1024, cols = 8;
        dect2::Fft fft(n);
        std::vector<dect2::cf32> f(n);
        std::vector<std::vector<double>> colDb(cols);
        const size_t win = 48000 / 4;   // 0.25 s
        for (size_t at = 48000; at + win <= bbC.size() - 48000; at += win) {
            std::vector<double> acc(n, 0.0);
            for (size_t o = at; o + n <= at + win; o += n / 2) {
                for (int i = 0; i < n; i++) f[i] = bbC[o + i] * (float)(0.5 - 0.5 * std::cos(2 * kPi * i / n));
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
    // T2: C and D left empty: only the FM part
    const std::vector<dect2::cf32> z2 = txWav(false, 3.0);
    if (!z2.empty()) {
        const double fmD = bandDb(z2, -kKaalFmEdgeHz, kKaalFmEdgeHz), cD = bandDb(z2, -kKaalFmSideHz - 9000, -kKaalFmSideHz + 9000), dD = bandDb(z2, kKaalFmSideHz - 9000, kKaalFmSideHz + 9000);
        const double toFm = 10 * std::log10(18000.0 / (2 * kKaalFmEdgeHz));   // the blocks' total to the FM part's, from mean densities
        std::printf("T2: with C and D empty, power at -125 kHz %.1f dB and +125 kHz %.1f dB to the FM part\n", cD - fmD + toFm, dD - fmD + toFm);
        CHECK(cD - fmD + toFm < -50 && dD - fmD + toFm < -50, "T2: a block is on air");
    }
}

// the owner's SDR++ file: 10 s of A + C + D, 1 MHz int16 IQ
static int wavOnly(const char* path) {
    const Station sc = station("KAAL C", "Song C", 700, 1300, 11, 10.5), sd = station("KAAL D", "Song D", 500, 1700, 12, 10.5);
    const size_t frames = std::min<size_t>(10 * kKaalFmAudioRate + 2000, std::min(sc.bb.size(), sd.bb.size()));
    std::vector<dect2::cf32> zs;
    airC_D(sc, sd, frames, zs, nullptr, nullptr);
    const bool ok = writeWav(path, zs);
    std::printf("%s %s (%.1f s)\n", ok ? "wrote" : "could not write", path, (double)zs.size() / kKaalFmRate);
    return ok ? 0 : 1;
}

int main(int argc, char** argv) {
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
