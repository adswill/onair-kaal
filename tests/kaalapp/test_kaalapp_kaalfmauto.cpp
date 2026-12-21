// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// The app's receiver (AutoReceiver) finds KAAL-FM by itself in a 1 MHz IQ stream with noise, from the signal the Transmit page's sender writes to a WAV
// file: three services (service 1 the FM programme named by RDS, services 2 and 3 the digital KAVA 16 kbit/s blocks hidden in the multiplex, by their
// KAAL-M names), service 1 plays first, then 2 and 3 play their own sound when picked. A plain FM stereo station (no blocks) is never taken, and a
// 250 kHz input (the multiplex fits in it) is taken too.
#include "auto_rx.h"
#include "kaal_fm.h"
#include "kaalm_tx.h"
#include "dect2/dsp/fftutil.h"
#include "dect2/dsp/resampler.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace kaalapp;

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL: " __VA_ARGS__); std::printf("\n"); fails++; } } while (0)
constexpr double kPi = 3.141592653589793;
constexpr double kIn = 1000000;   // an SDR-like input rate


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
// the sender of the Transmit page to a WAV file (456 kHz IQ); then noise, then brought to `rate`
static std::vector<dect2::cf32> onAir(bool blocks, double seconds, double rate) {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("kaalfmauto_test_" + std::to_string((long)std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(dir);
    const std::string path = (dir / "out.wav").string();
    KaalmTxConfig c;
    c.kind = TxKind::KaalFm;
    c.slot[0].source = std::make_shared<Tone2>(400, 1000); c.slot[0].name = "KAAL A"; c.slot[0].nowPlayingFn = [] { return std::string("Song A"); };
    if (blocks) {
        c.slot[1].source = std::make_shared<Tone2>(700, 1300); c.slot[1].name = "KAAL C"; c.slot[1].callsign = "CC1"; c.slot[1].nowPlayingFn = [] { return std::string("Song C"); };
        c.slot[2].source = std::make_shared<Tone2>(500, 1700); c.slot[2].name = "KAAL D"; c.slot[2].callsign = "DD1"; c.slot[2].nowPlayingFn = [] { return std::string("Song D"); };
    }
    c.toWav = true; c.wavPath = path; c.seconds = seconds; c.segmentSuperframes = 2; c.level = 1.f;
    KaalmTxController tx;
    std::string err;
    CHECK(tx.start(c, err), "start: %s", err.c_str());
    for (int i = 0; i < 9000 && tx.running(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    tx.stop();
    std::ifstream f(path, std::ios::binary);
    std::vector<char> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    f.close();
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    uint32_t data = 0;
    if (b.size() >= 44) std::memcpy(&data, &b[40], 4);
    std::vector<dect2::cf32> z;
    if (b.size() < 44 + (size_t)data) return z;
    const int16_t* s = reinterpret_cast<const int16_t*>(b.data() + 44);
    for (size_t i = 0; i < data / 4; i++) z.push_back(dect2::cf32(s[2 * i] / 32767.f, s[2 * i + 1] / 32767.f));
    std::mt19937 rng(9);
    std::normal_distribution<float> nz(0.f, 0.7f * 0.02f);   // FM carrier to noise about 37 dB in 200 kHz
    for (auto& v : z) v += dect2::cf32(nz(rng), nz(rng));
    dect2::RationalResampler rs;
    rs.configure(kKaalFmRate, rate);
    std::vector<dect2::cf32> out;
    rs.process(z.data(), z.size(), out);
    return out;
}
static std::vector<float> refTone(double hz, size_t n) {
    std::vector<float> r(n);
    for (size_t i = 0; i < n; i++) r[i] = (float)std::sin(2 * kPi * hz * (double)i / 48000);
    return r;
}
// the best normalised correlation of y against x over every lag
static double bestCorr(const std::vector<float>& x, const std::vector<float>& y) {
    size_t n = 1;
    while (n < x.size() + y.size()) n <<= 1;
    std::vector<dect2::cf32> a(n), b(n);
    for (size_t i = 0; i < x.size(); i++) a[i] = x[i];
    for (size_t i = 0; i < y.size(); i++) b[i] = y[i];
    dect2::Fft f((int)n);
    f.forward(a.data()); f.forward(b.data());
    for (size_t i = 0; i < n; i++) a[i] *= std::conj(b[i]);
    f.inverse(a.data());
    size_t lag = 0;
    for (size_t i = 0; i < n; i++) if (a[i].real() > a[lag].real()) lag = i;
    double xy = 0, xx = 0, yy = 0;
    for (size_t i = 0; i < y.size() && lag + i < x.size(); i++) { const double u = x[lag + i], v = y[i]; xy += u * v; xx += u * u; yy += v * v; }
    return xy / std::sqrt(xx * yy + 1e-30);
}

int main() {
    const auto t0 = std::chrono::steady_clock::now();
    const double secs = 15.0;
    const std::vector<dect2::cf32> z = onAir(true, secs, kIn);
    CHECK(z.size() > (size_t)(secs * kIn * 0.9), "the sender gave %zu samples", z.size());
    AutoReceiver rx;
    rx.setSilent(true);
    rx.configure(kIn);
    std::vector<float> heard;
    rx.setAudioTap([&](const int16_t* p, size_t n) { for (size_t i = 0; i < n; i++) heard.push_back(p[i] / 32767.f); });
    size_t at = 0;
    auto feedTo = [&](double s) {
        const size_t end = std::min(z.size(), (size_t)(s * kIn));
        for (; at < end; at += 10000) rx.feed(z.data() + at, std::min<size_t>(10000, end - at));
    };
    double foundAt = -1;
    for (double s = 0.25; s <= 10.0; s += 0.25) {
        feedTo(s);
        if (foundAt < 0 && rx.view().profileText == "KAAL-FM") foundAt = s;
    }
    // G1: found, three services with their names, service 1 plays
    {
        const AutoView v = rx.view();
        std::printf("G1: found after %.2f s; kind %d, %zu services:", foundAt, (int)v.kind, v.stations.size());
        for (const auto& t : v.stations) std::printf(" ['%s' live %d '%s' %s]", t.name.c_str(), t.live, t.nowPlaying.c_str(), t.format.c_str());
        std::printf(", selected %d, %s, %zu samples played\n", v.selected, v.quality.c_str(), heard.size());
        CHECK(foundAt > 0 && foundAt <= 4.0, "G1: KAAL-FM not found within 4 s");
        CHECK(v.kind == AutoKind::Music && v.stations.size() == 3 && v.selected == 0 && v.stationName == "KAAL A" && v.nowPlaying == "Song A" && v.quality == "Stereo",
              "G1: service 1 not shown as the FM programme with its RDS text");
        CHECK(v.stations.size() == 3 && v.stations[1].name == "KAAL C" && v.stations[2].name == "KAAL D" && v.stations[1].live && v.stations[2].live &&
              v.stations[1].nowPlaying == "Song C" && v.stations[2].nowPlaying == "Song D", "G1: services 2 and 3 not shown with their KAAL-M names");
        CHECK(heard.size() > 5 * 48000, "G1: service 1 was not played");
        CHECK(rx.slotCount() == 3, "G1: slot count %d", rx.slotCount());
    }
    // G2: service 2, then 3, each plays its own block
    for (int svc = 1; svc <= 2; svc++) {
        rx.setPlaySlot(svc);
        heard.clear();
        feedTo(10.0 + 2.5 * svc);
        const AutoView v = rx.view();
        const std::vector<float> want = refTone(svc == 1 ? 700 : 500, 15 * 48000), other = refTone(svc == 1 ? 500 : 700, 15 * 48000);   // the sent tones; the correlation finds the codec's delay
        const size_t seg = std::min<size_t>(heard.size(), 2 * 48000), mid = (heard.size() - seg) / 2;   // two seconds from the middle (the start and the end hold the codec's start and the feed's stop)
        const std::vector<float> tail(heard.begin() + (long)mid, heard.begin() + (long)(mid + seg));
        const double c = heard.size() > 48000 ? bestCorr(want, tail) : 0, x = heard.size() > 48000 ? bestCorr(other, tail) : 1;
        std::printf("G2 service %d: selected %d '%s' %s, %zu samples, correlation with its source %.3f, with the other %.3f\n", svc + 1, v.selected,
                    v.stationName.c_str(), v.quality.c_str(), heard.size(), c, x);
        CHECK(v.selected == svc && v.stationName == (svc == 1 ? "KAAL C" : "KAAL D") && c >= 0.9 && x < 0.5, "G2: service %d does not play its block", svc + 1);
    }
    // G3: a plain FM stereo station is not KAAL-FM
    {
        const std::vector<dect2::cf32> p = onAir(false, 5.0, kIn);
        AutoReceiver r2;
        r2.setSilent(true);
        r2.configure(kIn);
        bool taken = false;
        for (size_t a = 0; a < p.size(); a += 10000) { r2.feed(p.data() + a, std::min<size_t>(10000, p.size() - a)); taken = taken || r2.view().profileText == "KAAL-FM"; }
        std::printf("G3: plain FM stereo: taken as KAAL-FM %d, kind %d\n", taken, (int)r2.view().kind);
        CHECK(!taken && r2.view().kind == AutoKind::Searching, "G3: a plain FM station was taken as KAAL-FM");
    }
    // a 250 kHz input: the whole multiplex (blocks below 86 kHz) still fits, so it is taken like the wide ones; nothing breaks
    {
        const std::vector<dect2::cf32> p = onAir(true, 3.0, 250000);
        AutoReceiver r3;
        r3.setSilent(true);
        r3.configure(250000);
        for (size_t a = 0; a < p.size(); a += 4096) r3.feed(p.data() + a, std::min<size_t>(4096, p.size() - a));
        std::printf("250 kHz input: profile '%s'\n", r3.view().profileText.c_str());
        CHECK(r3.view().profileText == "KAAL-FM", "a 250 kHz input did not take KAAL-FM");
    }
    std::printf("%.1f s\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    if (fails) { std::printf("%d failed\n", fails); return 1; }
    std::puts("OK");
    return 0;
}
