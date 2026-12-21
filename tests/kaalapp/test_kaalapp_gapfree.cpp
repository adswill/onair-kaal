// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// No stutter on the SimTX link: the real network sink (leadSec as the app sets it) into a far end that takes the signal at its sample rate by the wall
// clock (a radio's DAC, tests/kaalapp/loopback_simtx.h), with the machine loaded by busy threads. A hole is a moment the clock wanted a sample and the socket
// had none. Parts by transmit kind: "lite" (push to talk, with the text that goes along and a text burst sent in the middle of the run), "kavl" (live),
// "kaalm". The kinds that make their signal as it is sent (Lite, KAVL) must keep the far end fed as steadily as KAAL-M, which makes it ahead of time.
#include "kaalm_tx.h"
#include "kavl_tx.h"
#include "live_audio_source.h"
#include "loopback_simtx.h"
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace kaalapp;
using namespace dect2;
using Clock = std::chrono::steady_clock;
static int fails = 0;
static double gKeyWall = 0;   // lite: steady-clock seconds at which the key went down
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d %s: ", __FILE__, __LINE__, #c); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

namespace {
class SineSource : public IAudioSource {
public:
    size_t read(float* x, size_t frames) override {
        for (size_t i = 0; i < frames; i++, n_++) { const float v = (float)(0.3 * std::sin(2 * M_PI * 440.0 * (double)n_ / 48000.0)); x[2 * i] = v; x[2 * i + 1] = v; }
        return frames;
    }
    int sampleRate() const override { return 48000; }
    int channels() const override { return 2; }
private:
    uint64_t n_ = 0;
};

struct Load {   // busy threads: another program using the cores
    std::atomic<bool> run{true};
    std::vector<std::thread> th;
    explicit Load(int n) { for (int i = 0; i < n; i++) th.emplace_back([this] { volatile double x = 1; while (run) for (int k = 0; k < 20000; k++) x = x * 1.0000001 + 1e-9; }); }
    ~Load() { run = false; for (auto& t : th) t.join(); }
};

// One run of `seconds` of the given kind; the text is sent in the middle (Lite: also along with the voice). Returns the far end's result.
kaaltest::SimTxResult runKind(const std::string& kind, double seconds, int loadThreads) {
    KaalmTxConfig c;
    double link = 48000;
    std::shared_ptr<LiveAudioSource> mic;
    if (kind == "lite") {
        c.kind = TxKind::KaalLite; c.liteFar = true;
        mic = std::make_shared<LiveAudioSource>();
        c.mic = mic;
    } else if (kind == "kavl") {
        c.kind = TxKind::Kavl; c.kavlSource = 1; c.kavlCamera = -1; c.kavlLoop = true;
        link = kavl::kSps * kavl::videoProfile(c.kavlProfile).symRate;
    } else {
        c.slot[0].source = std::make_shared<SineSource>();
    }
    if (getenv("GAP_RATE") && kind != "kavl") link = atof(getenv("GAP_RATE"));
    c.slot[0].callsign = "KAAL3"; c.slot[0].name = "Gap";
    c.seconds = 0;
    c.sampleRateHz = link;
    std::mutex stm; std::vector<std::pair<double, double>> steps;   // (when, since the step before) in ms
    if (kind == "lite") c.beforeSegment = [&](double) { static thread_local Clock::time_point last{}; const auto n = Clock::now(); std::lock_guard<std::mutex> l(stm); if (last.time_since_epoch().count()) steps.push_back({0, std::chrono::duration<double, std::milli>(n - last).count()}); last = n; };
    kaaltest::LoopbackSimTx sim;
    kaaltest::SimTxOptions so;
    so.paced = true; so.rate = link; so.prefillSec = getenv("GAP_PREFILL") ? atof(getenv("GAP_PREFILL")) : 0.02;   // a far end that starts its clock almost at once
    const int port = sim.start(so);
    if (!port) { CHECK(false, "no port"); return {}; }
    c.net.udp = false; c.net.toListener = true; c.net.host = "127.0.0.1"; c.net.port = port; c.net.leadSec = 1.5;   // as LinkConfig::net()
    KaalmTxController ctl;
    std::string err;
    if (!ctl.start(c, err)) { CHECK(false, "start: %s", err.c_str()); sim.stop(); return {}; }
    Load load(loadThreads);
    std::atomic<bool> stop{false};
    std::thread dev;
    if (mic) dev = std::thread([&] {   // a sound card: 10 ms pieces of voice
        std::vector<float> st(480 * 2);
        long long at = 0;
        auto next = Clock::now();
        while (!stop) {
            for (size_t i = 0; i < 480; i++, at++) { const float v = (float)(0.25 * std::sin(2 * M_PI * 200.0 * (double)at / 48000.0) * (std::sin(2 * M_PI * 3.0 * (double)at / 48000.0) > 0 ? 1 : 0.3)); st[2 * i] = st[2 * i + 1] = v; }
            mic->push(st.data(), 480);
            next += std::chrono::milliseconds(10);
            std::this_thread::sleep_until(next);
        }
    });
    const auto t0 = Clock::now();
    auto at = [&](double s) { std::this_thread::sleep_until(t0 + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(s))); };
    if (kind == "lite") {
        at(1.0); gKeyWall = std::chrono::duration<double>(Clock::now().time_since_epoch()).count(); ctl.setTalking(true);
        at(2.0); ctl.setLiteText("hello from the test");   // goes along with the voice
        at(3.0); ctl.sendLiteText("a text burst while the key is down");   // waits for the key to go up
        at(seconds * 0.6); ctl.setTalking(false);
        at(seconds * 0.6 + 0.3); ctl.sendLiteText("a text burst when idle");
        at(seconds * 0.8); ctl.setTalking(true);
    }
    at(seconds);
    stop = true;
    if (dev.joinable()) dev.join();
    printf("  %s: underruns %llu, longest gap between writes %.1f ms\n", kind.c_str(), (unsigned long long)ctl.underruns(), ctl.maxWriteGapMs());
    { std::lock_guard<std::mutex> l(stm); double mx = 0; size_t k = 0, at = 0; for (size_t i = 0; i < steps.size(); i++) if (steps[i].second > mx) { mx = steps[i].second; at = i; } k = steps.size(); if (k) printf("  sender steps: %zu, longest gap between two %.1f ms (step %zu)\n", k, mx, at); }
    if (kind != "kaalm") CHECK(ctl.underruns() == 0, "%s: %llu blocks of silence put into the signal (the sender had no piece ready)", kind.c_str(), (unsigned long long)ctl.underruns());
    ctl.stop();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    sim.stop();
    return sim.result();
}
}  // namespace

int main(int argc, char** argv) {
    const std::string only = argc > 1 ? argv[1] : "";
    const int load = argc > 2 ? atoi(argv[2]) : 2;
    int ran = 0;
    for (const char* k : {"kaalm", "lite", "kavl"}) {
        if (!only.empty() && only != k) continue;
        ran++;
        const kaaltest::SimTxResult r = runKind(k, 10.0, load);
        printf("%s: far end took %.2f s, %d holes, longest %.1f ms (at %.2f s), total %.1f ms\n", k, r.seconds, r.starveEvents, r.starveMaxMs, r.starveMaxAtSec, r.starveTotalMs);
        CHECK(r.seconds > 5.0, "the far end took only %.2f s", r.seconds);
        if (std::string(k) == "lite") {   // push to talk on the real sink path: the key goes down, the far end plays the first of the signal
            double d = -1;
            for (double w : r.onsetWall) if (w >= gKeyWall - 0.05) { d = (w - gKeyWall) * 1000; break; }
            printf("lite: key down to first signal at the far end %.0f ms\n", d);
            CHECK(d >= 0 && d <= 700, "lite: %.0f ms from the key to the far end (SimTX), limit 700", d);
        }
        CHECK(r.starveEvents == 0 && r.starveTotalMs < 5.0, "%s: %d holes, %.1f ms of signal missing", k, r.starveEvents, r.starveTotalMs);
    }
    CHECK(ran > 0, "no such part: %s", only.c_str());
    if (fails) { printf("%d FAILED\n", fails); return 1; }
    printf("all good\n");
    return 0;
}
