// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// KAAN-TV spectrum mask: every profile, sent through the real sender (KaalmTxController) to a link sink at the rates the app picks (the
// matched rate and a wide 1.6 MS/s link), must stay in its channel: out of the channel (beyond 10% of its width off the edge) at least
// 40 dB under the signal, and no sample at full scale (a clipped peak splatters). Decoding end to end is test_kaalapp_kaan_tv.
#include "auto_rx.h"
#include "kaalm_tx.h"
#include "tv_link.h"
#include "video_file.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>
#ifndef _WIN32
#include <unistd.h>
#endif

using namespace kaalapp;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)
constexpr double kPi = 3.14159265358979323846;

class Silence : public IAudioSource {
public:
    size_t read(float* x, size_t frames) override { std::memset(x, 0, frames * 2 * sizeof(float)); return frames; }
    int sampleRate() const override { return 48000; }
    int channels() const override { return 2; }
};
class Bars : public VideoSource {   // moving colour bars: every group differs
public:
    int width() const override { return 640; }
    int height() const override { return 360; }
    bool next(double t, int w, int h, uint8_t* yuv) override {
        static const uint8_t c[8][3] = {{255, 255, 255}, {0, 255, 255}, {255, 255, 0}, {0, 255, 0}, {255, 0, 255}, {0, 0, 255}, {255, 0, 0}, {0, 0, 0}};
        px_.resize(640 * 360 * 4);
        const int shift = (int)(t * 20) % 640;
        for (int y = 0; y < 360; y++) for (int x = 0; x < 640; x++) { const uint8_t* k = c[((x + shift) % 640) * 8 / 640]; uint8_t* p = &px_[((size_t)y * 640 + x) * 4]; p[0] = k[0]; p[1] = k[1]; p[2] = k[2]; p[3] = 255; }
        fitPicture(px_.data(), 640, 360, 640 * 4, 0, w, h, yuv);
        return true;
    }
    bool rewind() override { return true; }
private:
    std::vector<uint8_t> px_;
};

struct Grab { std::mutex mu; std::vector<dect2::cf32> iq; double rate = 0; };
class GrabSink : public dect2::TxSink {   // keeps what the sender writes
public:
    explicit GrabSink(Grab* g) : g_(g) {}
    bool open(const dect2::TxTune& t, std::string&) override { rate_ = t.sampleRate; g_->rate = rate_; return true; }
    bool write(const dect2::cf32* x, size_t n, std::string&) override { std::lock_guard<std::mutex> l(g_->mu); g_->iq.insert(g_->iq.end(), x, x + n); return true; }
    void close() override {}
    double sampleRate() const override { return rate_; }
private:
    double rate_ = 0;
    Grab* g_;
};

static void fft(std::vector<std::complex<double>>& a) {
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; i++) { size_t b = n >> 1; for (; j & b; b >>= 1) j ^= b; j ^= b; if (i < j) std::swap(a[i], a[j]); }
    for (size_t len = 2; len <= n; len <<= 1) {
        const std::complex<double> w = std::polar(1.0, -2 * kPi / (double)len);
        for (size_t i = 0; i < n; i += len) { std::complex<double> z = 1; for (size_t j = 0; j < len / 2; j++, z *= w) { const auto u = a[i + j], v = a[i + j + len / 2] * z; a[i + j] = u + v; a[i + j + len / 2] = u - v; } }
    }
}

struct Mask { double rms = 0, peak = 0, clip = 0, in = 0, near = 0, far = 0, burstDb = -300, burstRatio = 0; };

// The average spectrum (Hann, 4096 points) and, per 10 ms, the energy beyond the channel's edge guard against the whole signal.
static Mask measure(const std::vector<dect2::cf32>& iq, double rate, double width) {
    const size_t N = 4096;
    const double guard = 0.10 * width, edge = width / 2;
    std::vector<double> psd(N, 0.0);
    std::vector<double> burst;
    const size_t hop = (size_t)(rate * 0.010);
    size_t cnt = 0;
    for (size_t o = (size_t)(rate * 1.0); o + N <= iq.size(); o += hop) {   // from 1 s on: the start-up is not the signal
        std::vector<std::complex<double>> a(N);
        for (size_t i = 0; i < N; i++) a[i] = std::complex<double>(iq[o + i]) * (0.5 - 0.5 * std::cos(2 * kPi * (double)i / (double)N));
        fft(a);
        double out = 0, all = 0;
        for (size_t k = 0; k < N; k++) {
            const double f = ((k < N / 2) ? (double)k : (double)k - (double)N) * rate / (double)N, p = std::norm(a[k]);
            psd[k] += p; all += p;
            if (std::fabs(f) > edge + guard) out += p;
        }
        burst.push_back(out / (all + 1e-30));
        cnt++;
    }
    Mask m;
    { double e = 0; size_t big = 0; for (const auto& x : iq) { const double a = std::abs(x); e += a * a; m.peak = std::max(m.peak, a); if (a > 0.98) big++; } m.rms = std::sqrt(e / (double)iq.size()); m.clip = (double)big / (double)iq.size(); }
    double pin = 0, nin = 0, pnear = 0, nnear = 0, pfar = 0, nfar = 0;
    for (size_t k = 0; k < N; k++) {
        const double f = std::fabs(((k < N / 2) ? (double)k : (double)k - (double)N) * rate / (double)N), p = psd[k] / (double)std::max<size_t>(1, cnt);
        if (f < 0.9 * edge) { pin += p; nin++; }
        else if (f > edge + guard && f < edge + guard + 0.3 * width) { pnear += p; nnear++; }
        else if (f > edge + guard + 0.3 * width && f < rate / 2 * 0.98) { pfar += p; nfar++; }
    }
    pin /= std::max(1.0, nin);
    m.in = 10 * std::log10(pin + 1e-30);
    m.near = nnear > 0 ? 10 * std::log10(pnear / nnear / pin + 1e-30) : -300;   // per-bin level against the in-channel level
    m.far = nfar > 0 ? 10 * std::log10(pfar / nfar / pin + 1e-30) : -300;
    if (!burst.empty()) {
        std::vector<double> s = burst; std::sort(s.begin(), s.end());
        const double med = s[s.size() / 2], mx = s.back();
        m.burstDb = 10 * std::log10(mx + 1e-30);
        m.burstRatio = mx / (med + 1e-30);
    }
    return m;
}

static std::vector<dect2::cf32> send(int prof, double linkRate, double seconds, double& rateOut) {
    Grab g;
    KaalmTxConfig c;
    c.kind = TxKind::KaanTv;
    c.tvProfile = prof;
    c.tvVideo = std::make_shared<Bars>();
    c.slot[0].source = std::make_shared<Silence>();
    c.slot[0].name = "TV Test"; c.slot[0].callsign = "LY3TV";
    c.sampleRateHz = linkRate; c.seconds = seconds; c.toWav = false;
    c.sinkFactory = [&g] { return std::unique_ptr<dect2::TxSink>(new GrabSink(&g)); };
    KaalmTxController tx;
    std::string err;
    CHECK(tx.start(c, err), "profile %d start: %s", prof, err.c_str());
    for (int i = 0; i < 6000 && tx.running(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    tx.stop();
    rateOut = g.rate;
    return g.iq;
}

int main(int argc, char** argv) {
#ifndef _WIN32
    // Memory the sender reads past the end of a buffer holds whatever the heap had there, so a bug of that kind showed only now and then (profile 1 once
    // in a few runs, as a 1.4 peak and splatter). Fill every freed block with a loud pattern, and run again as that process, so it shows every time.
    if (!std::getenv("KAAN_TV_MASK_SCRIBBLED")) {
        setenv("KAAN_TV_MASK_SCRIBBLED", "1", 1);
        setenv("MallocScribble", "1", 1);        // macOS: freed blocks 0x55
        setenv("MallocPreScribble", "1", 1);     // macOS: new blocks 0xaa
        setenv("MALLOC_PERTURB_", "85", 1);      // glibc: new blocks 0x55, freed blocks 0xaa
        execv(argv[0], argv);
    }
#endif
    const double wide = 1600000;
    const int only = argc > 1 ? std::atoi(argv[1]) : -1;
    for (int prof = 0; prof < kaan::kTvProfiles; prof++) {
        if (only >= 0 && prof != only) continue;
        const double width = kaan::tvChannelHz(prof);
        const double rates[2] = {kaalmMatchRateHz(width), wide};
        for (double want : rates) {
            double rate = 0;
            const std::vector<dect2::cf32> iq = send(prof, want, 3.0, rate);
            CHECK(iq.size() > (size_t)(2.5 * rate) && std::fabs(rate - want) < 1, "profile %d at %.0f: %zu samples, rate %.0f", prof, want, iq.size(), rate);
            if (iq.size() < (size_t)(2.5 * rate)) continue;
            const Mask m = measure(iq, rate, width);
            std::printf("profile %d (%.0f kHz) link %.0f kHz: near %.1f dB, far %.1f dB (per bin, vs in channel); peak %.3f\n", prof, width / 1e3, rate / 1e3, m.near, m.far, m.peak);
            CHECK(m.near < -40, "profile %d at %.0f kHz: next to the channel %.1f dB (want under -40)", prof, rate / 1e3, m.near);
            CHECK(m.far < -40, "profile %d at %.0f kHz: far from the channel %.1f dB (want under -40)", prof, rate / 1e3, m.far);
            CHECK(m.clip == 0 && m.peak < 1.0, "profile %d at %.0f kHz: peak %.3f, %.5f of the samples at full scale (clipping splatters)", prof, rate / 1e3, m.peak, m.clip);
        }
    }
    if (fails) { std::printf("%d FAILED\n", fails); return 1; }
    std::printf("kaan_tv_mask ok\n");
    return 0;
}
