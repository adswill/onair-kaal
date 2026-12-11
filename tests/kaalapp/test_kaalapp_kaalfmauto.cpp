// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// The app's receiver (AutoReceiver) finds KAAL-FM by itself in a 1 MHz IQ stream with noise: three stations (the FM programme named by RDS,
// blocks C and D by their KAAL-M names), service 1 plays first, then 2 and 3 play their own sound when picked. A plain FM stereo station
// (no blocks) is never taken, and a 250 kHz input (too narrow for the blocks) neither crashes nor takes it.
#include "auto_rx.h"
#include "kaal_fm.h"
#include "dect2/dsp/fftutil.h"
#include "dect2/dsp/resampler.h"
#include "dect2/kaalm/generator.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

using namespace kaalapp;

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL: " __VA_ARGS__); std::printf("\n"); fails++; } } while (0)
constexpr double kPi = 3.141592653589793;
constexpr double kIn = 1000000;   // an SDR-like input rate

// a KAAL-M station of the sideband profile: its baseband and the left channel it carries
struct Station { std::vector<dect2::cf32> bb; std::vector<float> left; };
static Station station(const char* name, const char* song, double f1, double f2, unsigned seed, double seconds) {
    using namespace dect2::kaalm;
    Generator g;
    g.setProfile((ProfileId)kKaalFmSideProfile);
    SlotInput in;
    in.channels = 2; in.name = name;
    const size_t n = (size_t)(48000 * seconds);
    in.pcm.resize(2 * n);
    std::mt19937 rng(seed);
    std::normal_distribution<float> nd(0.f, 0.02f);
    Station st;
    for (size_t i = 0; i < n; i++) {
        const double t = (double)i / 48000;
        in.pcm[2 * i] = (float)(0.3 * std::sin(2 * kPi * f1 * t)) + nd(rng);
        in.pcm[2 * i + 1] = (float)(0.3 * std::sin(2 * kPi * f2 * t)) + nd(rng);
        st.left.push_back(in.pcm[2 * i]);
    }
    g.setSlot(0, in);
    StationMetadata md;
    md.stationName = name; md.nowPlaying = song;
    g.setMetadata(md);
    st.bb = g.renderBaseband();
    return st;
}
// A (tones 400 / 1000 Hz, RDS) with C and D (or none), noise, brought to `rate`
static std::vector<dect2::cf32> onAir(const Station* c, const Station* d, double seconds, double rate) {
    KaalFmModulator mod(50, c ? kKaalFmSideC | kKaalFmSideD : 0);
    KaalFmText tx;
    tx.ps = "KAAL A"; tx.radioText = "Song A";
    mod.setText(tx);
    const size_t frames = (size_t)(48000 * seconds);
    std::vector<float> lr(2 * frames);
    for (size_t i = 0; i < frames; i++) {
        const double t = (double)i / 48000;
        lr[2 * i] = (float)(0.3 * std::sin(2 * kPi * 400 * t)); lr[2 * i + 1] = (float)(0.3 * std::sin(2 * kPi * 1000 * t));
    }
    std::vector<dect2::cf32> z;
    for (size_t at = 0; at < frames; at += 4800) {
        const size_t b = std::min<size_t>(4800, frames - at);
        mod.process(lr.data() + 2 * at, b, z, c ? c->bb.data() + at : nullptr, d ? d->bb.data() + at : nullptr);
    }
    std::mt19937 rng(9);
    std::normal_distribution<float> nz(0.f, 0.7f * 0.05f);   // FM carrier to noise about 27 dB in 200 kHz, each block about 15 dB
    for (auto& v : z) v += dect2::cf32(nz(rng), nz(rng));
    dect2::RationalResampler rs;
    rs.configure(kKaalFmRate, rate);
    std::vector<dect2::cf32> out;
    rs.process(z.data(), z.size(), out);
    return out;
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
    const Station sc = station("KAAL C", "Song C", 700, 1300, 11, secs + 0.5), sd = station("KAAL D", "Song D", 500, 1700, 12, secs + 0.5);
    const std::vector<dect2::cf32> z = onAir(&sc, &sd, secs, kIn);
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
    // G1: found, three stations with their names, service 1 plays
    {
        const AutoView v = rx.view();
        std::printf("G1: found after %.2f s; kind %d, %zu stations:", foundAt, (int)v.kind, v.stations.size());
        for (const auto& t : v.stations) std::printf(" ['%s' live %d '%s' %s]", t.name.c_str(), t.live, t.nowPlaying.c_str(), t.format.c_str());
        std::printf(", selected %d, %s, %zu samples played\n", v.selected, v.quality.c_str(), heard.size());
        CHECK(foundAt > 0 && foundAt <= 3.0, "G1: KAAL-FM not found within 3 s");
        CHECK(v.kind == AutoKind::Music && v.stations.size() == 3 && v.selected == 0 && v.stationName == "KAAL A" && v.nowPlaying == "Song A" && v.quality == "Stereo",
              "G1: service 1 not shown as the FM programme with its RDS text");
        CHECK(v.stations.size() == 3 && v.stations[1].name == "KAAL C" && v.stations[2].name == "KAAL D" && v.stations[1].live && v.stations[2].live &&
              v.stations[1].nowPlaying == "Song C" && v.stations[2].nowPlaying == "Song D", "G1: blocks C and D not shown with their KAAL-M names");
        CHECK(heard.size() > 5 * 48000, "G1: service 1 was not played");
        CHECK(rx.slotCount() == 3, "G1: slot count %d", rx.slotCount());
    }
    // G2: service 2, then 3, each plays its own block
    for (int svc = 1; svc <= 2; svc++) {
        rx.setPlaySlot(svc);
        heard.clear();
        feedTo(10.0 + 2.5 * svc);
        const AutoView v = rx.view();
        const Station& want = svc == 1 ? sc : sd;
        const Station& other = svc == 1 ? sd : sc;
        const std::vector<float> tail(heard.end() - (long)std::min<size_t>(heard.size(), 2 * 48000), heard.end());
        const double c = heard.size() > 48000 ? bestCorr(want.left, tail) : 0, x = heard.size() > 48000 ? bestCorr(other.left, tail) : 1;
        std::printf("G2 service %d: selected %d '%s' %s, %zu samples, correlation with its source %.3f, with the other %.3f\n", svc + 1, v.selected,
                    v.stationName.c_str(), v.quality.c_str(), heard.size(), c, x);
        CHECK(v.selected == svc && v.stationName == (svc == 1 ? "KAAL C" : "KAAL D") && c >= 0.9 && x < 0.5, "G2: service %d does not play its block", svc + 1);
    }
    // G3: a plain FM stereo station is not KAAL-FM
    {
        const std::vector<dect2::cf32> p = onAir(nullptr, nullptr, 4.0, kIn);
        AutoReceiver r2;
        r2.setSilent(true);
        r2.configure(kIn);
        bool taken = false;
        for (size_t a = 0; a < p.size(); a += 10000) { r2.feed(p.data() + a, std::min<size_t>(10000, p.size() - a)); taken = taken || r2.view().profileText == "KAAL-FM"; }
        std::printf("G3: plain FM stereo: taken as KAAL-FM %d, kind %d\n", taken, (int)r2.view().kind);
        CHECK(!taken && r2.view().kind == AutoKind::Searching, "G3: a plain FM station was taken as KAAL-FM");
    }
    // a 250 kHz input: the blocks do not fit, nothing is taken, nothing breaks
    {
        const std::vector<dect2::cf32> p = onAir(&sc, &sd, 2.0, 250000);
        AutoReceiver r3;
        r3.setSilent(true);
        r3.configure(250000);
        for (size_t a = 0; a < p.size(); a += 4096) r3.feed(p.data() + a, std::min<size_t>(4096, p.size() - a));
        std::printf("250 kHz input: profile '%s'\n", r3.view().profileText.c_str());
        CHECK(r3.view().profileText != "KAAL-FM", "a 250 kHz input took KAAL-FM");
    }
    std::printf("%.1f s\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    if (fails) { std::printf("%d failed\n", fails); return 1; }
    std::puts("OK");
    return 0;
}
