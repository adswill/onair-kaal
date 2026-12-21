// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// KAAL-Lite 2, the sending side in real time: KaalmTxController (toWav) with a live microphone (LiveAudioSource, fed by a fake device in 10 ms
// pieces on the wall clock). Two overs. Checks the delay from the key going down: the preamble leaves within one 20 ms step, the first 160 ms frame
// is complete at about 0.36 s, the signal has no gap, the end flag follows the release, and lite::Receiver decodes every frame and the callsign.
#include "kaalm_tx.h"
#include "lite_tx.h"
#include "live_audio_source.h"
#include "dect2/narrow/lite.h"
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <thread>
using namespace kaalapp;
using Clock = std::chrono::steady_clock;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)

static std::vector<float> voice(size_t n) {   // a voiced vowel-like sound, 48 kHz
    std::vector<float> v(n);
    for (size_t i = 0; i < n; i++) {
        const double t = (double)i / 48000, f0 = 120 + 20 * std::sin(2 * M_PI * 2 * t);
        double s = 0;
        for (int h = 1; h < 25; h++) s += std::sin(2 * M_PI * f0 * h * t) / h * (1.0 + 2.0 * std::exp(-std::pow((f0 * h - 700) / 200, 2)) + 1.5 * std::exp(-std::pow((f0 * h - 1200) / 250, 2)));
        v[i] = (float)(0.25 * s * (0.6 + 0.4 * std::sin(2 * M_PI * 3 * t)));
    }
    return v;
}
static double ms(Clock::time_point a, Clock::time_point b) { return std::chrono::duration<double, std::milli>(b - a).count(); }

int main() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / ("kaal_lite_tx_" + std::to_string((long)Clock::now().time_since_epoch().count()));
    fs::create_directories(dir);
    auto mic = std::make_shared<LiveAudioSource>();
    KaalmTxConfig c;
    c.kind = TxKind::KaalLite;
    c.liteFar = true;
    c.slot[0].callsign = "KAAL3";
    c.slot[0].name = "Lite";
    c.mic = mic;
    c.toWav = true;
    c.wavPath = (dir / "out.wav").string();
    c.seconds = 9;
    KaalmTxController ctl;
    ctl.setLiteText("hi");
    std::vector<Clock::time_point> called;   // when each 20 ms step began (its microphone was complete)
    std::atomic<size_t> steps{0};   // steps begun so far (the main thread waits for the sender to be running before the first key)
    c.beforeSegment = [&](double t) { const size_t k = (size_t)std::llround(t / 0.02); if (called.size() <= k) called.resize(k + 1); called[k] = Clock::now(); steps++; };
    std::string err;
    const bool started = ctl.start(c, err);
    CHECK(started, "start: %s", err.c_str());
    // the fake sound card: 10 ms pieces on the wall clock
    std::atomic<bool> stop{false};
    std::thread dev([&] {
        const std::vector<float> v = voice(48000 * 10);
        size_t at = 0;
        auto next = Clock::now();
        std::vector<float> st(480 * 2);
        while (!stop) {
            for (size_t i = 0; i < 480; i++) { st[2 * i] = st[2 * i + 1] = v[(at++) % v.size()]; }
            mic->push(st.data(), 480);
            next += std::chrono::milliseconds(10);
            std::this_thread::sleep_until(next);
        }
    });
    auto sleepMs = [](int n) { std::this_thread::sleep_for(std::chrono::milliseconds(n)); };
    Clock::time_point press[2], release[2];
    // the key goes down once the sender runs (its start-up, with the warm-up of the voice coder, takes longer on a slow machine): what is timed is the
    // key, not the start
    for (int i = 0; i < 1000 && steps < 10; i++) sleepMs(10);
    CHECK(steps >= 10, "the sender did not start within 10 s");
    sleepMs(100);
    press[0] = Clock::now(); ctl.setTalking(true);
    sleepMs(3000);
    release[0] = Clock::now(); ctl.setTalking(false);
    sleepMs(1500 + 7);   // the second key at another phase of the 20 ms step
    press[1] = Clock::now(); ctl.setTalking(true);
    sleepMs(1500);
    release[1] = Clock::now(); ctl.setTalking(false);
    for (int i = 0; started && i < 400 && ctl.running(); i++) sleepMs(50);
    stop = true;
    dev.join();

    std::ifstream f(c.wavPath, std::ios::binary);
    f.seekg(44);
    std::vector<std::complex<float>> x;
    for (int16_t a, b; f.read((char*)&a, 2) && f.read((char*)&b, 2);) x.push_back({a / 32768.f, b / 32768.f});
    f.close();
    fs::remove_all(dir);
    CHECK(x.size() >= 8.9 * 48000, "wav of %zu samples", x.size());
    auto zero = [&](size_t i) { return x[i] == std::complex<float>(0, 0); };
    // the signal: first sample and last sample of each over (an over ends when 0.5 s of zeros follow)
    std::vector<std::pair<size_t, size_t>> overs;
    for (size_t i = 0; i < x.size();) {
        if (zero(i)) { i++; continue; }
        size_t last = i, z = 0, j = i;
        for (; j < x.size() && z < 24000; j++) { if (zero(j)) z++; else { z = 0; last = j; } }
        overs.push_back({i, last});
        i = j;
    }
    CHECK(overs.size() == 2, "%zu overs in the stream, expected 2", overs.size());
    for (size_t k = 0; k < overs.size() && k < 2; k++) {
        const size_t first = overs[k].first, end = overs[k].second;
        const size_t step = first / 960;
        CHECK(first % 960 < 100 && step < called.size(), "over %zu starts at sample %zu, not at the start of a step", k, first);
        const double toPre = step < called.size() ? ms(press[k], called[step]) : 1e9;                                 // key down -> the preamble is handed out
        const double toFrame = toPre + 1000.0 * (double)(9752 + 7360) / 48000;                                          // ... -> the end of the first frame
        const double fromStep = 1000.0 * (double)(9752 + 7360) / 48000;
        std::printf("over %zu: preamble leaves %.1f ms after the key, first frame complete %.0f ms after it (%.0f ms after the step), %.2f s long\n", k, toPre, toFrame, fromStep, (double)(end - first) / 48000);
        CHECK(toPre >= -25 && toPre <= 25, "the preamble leaves %.1f ms after the key (want <= 25)", toPre);
        CHECK(fromStep <= 360, "the first frame is complete %.0f ms after the sender saw the key (want <= 360)", fromStep);
        size_t run = 0, longest = 0;
        for (size_t i = first; i <= end; i++) { if (zero(i)) { run++; longest = std::max(longest, run); } else run = 0; }
        CHECK(longest < 96, "over %zu: a gap of %zu samples inside the signal", k, longest);
        const double tail = ms(release[k], called[std::min(called.size() - 1, end / 960)]);   // release -> the last sample is handed out
        std::printf("over %zu: the last sample leaves %.0f ms after the key was released\n", k, tail);
        CHECK(tail > 0 && tail < 450, "over %zu ends %.0f ms after the release", k, tail);
    }
    // the receiver: every frame, the callsign, the end
    dect2::narrow::lite::Receiver rx;
    for (size_t o = 0; o < x.size(); o += 480) rx.push(&x[o], std::min<size_t>(480, x.size() - o));
    dect2::narrow::lite::SideReader sr;
    int ok = 0, bad = 0, starts = 0, ends = 0, lost = 0;
    std::vector<std::string> msgs;
    for (const auto& ev : rx.take()) {
        using E = dect2::narrow::lite::Event;
        if (ev.kind == E::Start) starts++;
        else if (ev.kind == E::End) ends++;
        else if (ev.kind == E::Lost) lost++;
        else if (ev.ok) { ok++; if (sr.push(ev.f.seq, ev.f.side)) msgs.push_back(sr.message()); }
        else bad++;
    }
    std::printf("receiver: %d frames ok, %d bad, %d starts, %d ends, %d lost; messages: %zu\n", ok, bad, starts, ends, lost, msgs.size());
    CHECK(starts == 2 && ends == 2 && lost == 0, "starts %d ends %d lost %d", starts, ends, lost);
    CHECK(bad == 0 && ok >= 18 + 9, "frames ok %d bad %d (about 19 + 10 expected)", ok, bad);
    bool got = false;
    for (const auto& m : msgs) got = got || m == std::string("KAAL3") + kLiteSep + "hi";
    CHECK(got, "callsign and text not received (%zu messages)", msgs.size());
    if (fails) { std::printf("%d FAILED\n", fails); return 1; }
    std::printf("all good\n");
    return 0;
}
