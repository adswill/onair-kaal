// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// onair-kaal transmit when the link to the transmitter program stalls (127.0.0.1 stand-in for SimTX, the real network sink, real pacing):
//  1. the sender is held for 1.2 s once, early in the transmission: with the 1.5 s lead the radio-like far end never runs dry (no hole, no run of exact zeros), also when it takes
//     0.45 s of signal into its own buffer at the start; with no lead it does, which is what pins the lead;
//  2. the far end stops reading altogether: Stop (stopAsync) returns at once, the window-thread-like getters never wait, and the send ends within a
//     second although a write is waiting on the full socket.
#include "kaalm_tx.h"
#include "loopback_simtx.h"
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <thread>

using namespace kaalapp;
using namespace dect2;
using namespace dect2::kaalm;
static int fails = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

namespace {
class SineSource : public IAudioSource {
public:
    size_t read(float* x, size_t frames) override {
        for (size_t i = 0; i < frames; i++, n_++) {
            const float v = (float)(0.3 * std::sin(2 * M_PI * 440.0 * (double)n_ / 48000.0) + 0.1 * std::sin(2 * M_PI * 1370.0 * (double)n_ / 48000.0));
            x[2 * i] = v; x[2 * i + 1] = v;
        }
        return frames;
    }
    int sampleRate() const override { return 48000; }
    int channels() const override { return 2; }
private:
    uint64_t n_ = 0;
};

// the real network sink; once, a long hold in write(): the sending thread woken late or the link slow
class StallSink : public TxSink {
public:
    StallSink(std::unique_ptr<TxSink> in, int ms, double atSec) : in_(std::move(in)), ms_(ms), at_(atSec) {}
    bool open(const TxTune& t, std::string& e) override { rate_ = t.sampleRate; t0_ = std::chrono::steady_clock::now(); return in_->open(t, e); }
    bool write(const cf32* x, size_t n, std::string& e) override {
        sent_ += n;
        if (!done_ && (double)sent_ / rate_ >= at_) {
            done_ = true;
            const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0_).count();
            printf("             hold at %.2f s of signal, %.2f s after open: %.2f s ahead of the clock\n", (double)sent_ / rate_, wall, (double)sent_ / rate_ - wall);
            const auto h0 = std::chrono::steady_clock::now();
            std::this_thread::sleep_for(std::chrono::milliseconds(ms_));
            printf("             held for %.1f ms\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - h0).count());
        }
        return in_->write(x, n, e);
    }
    void close() override { in_->close(); }
    double sampleRate() const override { return in_->sampleRate(); }
    bool realtime() const override { return in_->realtime(); }
private:
    std::unique_ptr<TxSink> in_;
    int ms_; double at_; double rate_ = 1; size_t sent_ = 0; bool done_ = false;
    std::chrono::steady_clock::time_point t0_;
};

// what the window thread calls every frame: it must never wait on the sender, the producer or the link
struct UiProbe {
    explicit UiProbe(KaalmTxController& c) : ctl(c), th([this] { loop(); }) {}
    ~UiProbe() { stop(); }
    void stop() { run = false; if (th.joinable()) th.join(); }
    double maxMs() const { return worst.load(); }
    KaalmTxController& ctl;
    std::atomic<bool> run{true};
    std::atomic<double> worst{0};
    std::thread th;
    void loop() {
        while (run) {
            const auto t0 = std::chrono::steady_clock::now();
            volatile size_t sink = 0;
            sink = sink + ctl.status().size() + ctl.lastError().size();
            volatile double d = ctl.seconds() + ctl.maxWriteGapMs() + ctl.cpuLoad() + ctl.producedSeconds() + ctl.peak() + (double)ctl.underruns() + (ctl.running() ? 1 : 0);
            (void)d;
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            if (ms > worst.load()) worst = ms;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }
};

struct Run {
    kaaltest::SimTxResult farEnd;   // (not "far": a macro in the Windows headers, like "near" and "small")
    double uiMs = 0, stopMs = 0, endMs = 0;
    bool ended = true;
};

ProfileId firstRow() {
    for (const auto& r : kaalmRows(1, true)) if (r.ok) return r.id;
    return ProfileId::Layered2x24;
}

// The lead is full within a fraction of a second (two finished segments wait before the first write), so a stall early in a transmission is covered too.
// The case where the far end takes 0.45 s first has the least margin (1.55 s against the 1.2 s hold) and a hosted macOS runner, whose timers wake up to
// 0.15 s late, once opened a 59 ms hole in it at 3 s: that one case holds at 6 s.
constexpr double kHoldAtSec = 3.0, kDeepHoldAtSec = 6.0;

// leadSec on the sink; senderStallMs: hold the sender once at holdAtSec of signal; farStopAt/farStopSec: the far end stops reading; stopAfterSec > 0: press Stop then
Run runOnce(double leadSec, int senderStallMs, double farStopAt, double farStopSec, double stopAfterSec, int sndBufMax = 0, double farStartSec = 0.25, double holdAtSec = kHoldAtSec) {
    const ProfileId id = firstRow();
    const BroadcastProfile& p = profileById(id);
    const OfdmConfig oc = ofdmConfigFor(p);
    const double link = p.sampleRate;
    kaaltest::LoopbackSimTx sim;
    kaaltest::SimTxOptions so;
    so.paced = true; so.rate = link; so.symbolSamples = (int)std::lround((oc.fftSize + oc.cpLen) * link / oc.fs);
    so.prefillSec = farStartSec;
    so.readStallAtSec = farStopAt; so.readStallSec = farStopSec;
    const int port = sim.start(so);
    Run out;
    if (!port) { CHECK(false); return out; }
    KaalmTxConfig c;
    c.profile = id;
    for (int i = 0; i < p.slots && i < 8; i++) { c.slot[i].source = std::make_shared<SineSource>(); c.slot[i].name = "Stall" + std::to_string(i); c.slot[i].callsign = "TEST"; }
    c.seconds = stopAfterSec > 0 ? 0 : 12;
    c.sampleRateHz = link;
    c.segmentSuperframes = 2;
    c.net.udp = false; c.net.toListener = true; c.net.host = "127.0.0.1"; c.net.port = port; c.net.leadSec = leadSec;
    c.net.sndBufMax = sndBufMax;
    if (senderStallMs > 0) { const TxNetConfig nc = c.net; c.sinkFactory = [nc, senderStallMs, holdAtSec] { return std::unique_ptr<TxSink>(new StallSink(makeNetTxSink(nc), senderStallMs, holdAtSec)); }; }
    KaalmTxController ctl;
    std::string err;
    if (!ctl.start(c, err)) { fprintf(stderr, "start: %s\n", err.c_str()); CHECK(false); sim.stop(); return out; }
    UiProbe ui(ctl);
    const auto t0 = std::chrono::steady_clock::now();
    auto since = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
    if (stopAfterSec > 0) {
        while (since() < stopAfterSec) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        const auto s0 = std::chrono::steady_clock::now();
        ctl.stopAsync();
        out.stopMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - s0).count();
        while (ctl.running() && std::chrono::duration<double>(std::chrono::steady_clock::now() - s0).count() < 4.0) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        out.endMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - s0).count();
        out.ended = !ctl.running();
    } else {
        while (ctl.running() && since() < 40) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        out.ended = !ctl.running();
    }
    ui.stop();
    out.uiMs = ui.maxMs();
    ctl.stop();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    sim.stop();
    out.farEnd = sim.result();
    return out;
}
}  // namespace

// Every part by itself: "lead", "deep", "bare", "small", "smallstuck", "stuck". No argument: one after another.
int main(int argc, char** argv) {
    const std::string only = argc > 1 ? argv[1] : "";
    const auto part = [&](const char* n) { return only.empty() || only == n; };
    if (part("lead")) {
    // 1. a 1.2 s hold of the sender, with and without the lead
    const Run lead = runOnce(1.5, 1200, 0, 0, 0);
    printf("lead 1.5 s : far end starvation %.1f ms in total, longest %.1f ms (%d events), exact-zero run %.2f ms, window-thread getters %.2f ms, ended %d\n", lead.farEnd.starveTotalMs, lead.farEnd.starveMaxMs, lead.farEnd.starveEvents, lead.farEnd.zeroRunMaxMs, lead.uiMs, lead.ended);
    printf("             longest hole at %.2f s of signal; the far end itself was not running for up to %.1f ms\n", lead.farEnd.starveMaxAtSec, lead.farEnd.loopLateMaxMs);
    CHECK(lead.ended);
    CHECK(lead.farEnd.starveTotalMs < 50);
    CHECK(lead.farEnd.zeroRunMaxMs < 1.0 || lead.farEnd.zeroRunAtSec > 11.0);   // (the silence that ends a stream is not a hole)
    CHECK(lead.uiMs < 16);
    }
    if (part("deep")) {
    // the far end takes more into its own buffer before its clock starts (a radio program with a longer start buffer, or a socket that already held more
    // at its first read): that signal has left the socket, and the hold must still be covered
    const Run deep = runOnce(1.5, 1200, 0, 0, 0, 0, 0.45, kDeepHoldAtSec);
    printf("far end takes 0.45 s first: starvation %.1f ms in total, longest %.1f ms (%d events), ended %d\n", deep.farEnd.starveTotalMs, deep.farEnd.starveMaxMs, deep.farEnd.starveEvents, deep.ended);
    CHECK(deep.ended);
    CHECK(deep.farEnd.starveTotalMs < 50);
    }
    if (part("bare")) {
    const Run bare = runOnce(0, 1200, 0, 0, 0);
    printf("no lead    : far end starvation %.1f ms in total, longest %.1f ms (%d events), exact-zero run %.2f ms\n", bare.farEnd.starveTotalMs, bare.farEnd.starveMaxMs, bare.farEnd.starveEvents, bare.farEnd.zeroRunMaxMs);
    CHECK(bare.farEnd.starveTotalMs > 500);   // the control: without the lead the hold is a hole of the same size

    }
    if (part("small")) {
    // the same with a system that gives only a small send buffer (a Linux default): the lead must hold all the same, and Stop must still end the send
    const Run tight = runOnce(1.5, 1200, 0, 0, 0, 65536);
    printf("small buffer: far end starvation %.1f ms in total, longest %.1f ms (%d events), exact-zero run %.2f ms, ended %d\n", tight.farEnd.starveTotalMs, tight.farEnd.starveMaxMs, tight.farEnd.starveEvents, tight.farEnd.zeroRunMaxMs, tight.ended);
    printf("             longest hole at %.2f s of signal; the far end itself was not running for up to %.1f ms\n", tight.farEnd.starveMaxAtSec, tight.farEnd.loopLateMaxMs);
    CHECK(tight.ended);
    CHECK(tight.farEnd.starveTotalMs < 50);
    CHECK(tight.farEnd.zeroRunMaxMs < 1.0 || tight.farEnd.zeroRunAtSec > 11.0);   // (the silence that ends a stream may already have arrived: not a hole)
    CHECK(tight.farEnd.seconds > 11.0);   // of 12 s: what still waited in the queue at the end was sent, not thrown away
    }
    if (part("smallstuck")) {
    const Run tightStuck = runOnce(1.5, 0, 2.0, 60.0, 3.5, 65536);   // Stop while the queue's feeder waits on the full socket
    printf("small buffer, far end stuck: send ended after %.0f ms (ended %d)\n", tightStuck.endMs, tightStuck.ended);
    CHECK(tightStuck.ended);
    CHECK(tightStuck.endMs < 1000);

    }
    if (part("stuck")) {
    // 2. the far end stops reading for good at 2 s; Stop at 4.5 s, while a write waits on the full socket (it would give up by itself after 2 s without progress)
    const Run stuck = runOnce(1.5, 0, 2.0, 60.0, 4.5);
    printf("far end stuck: stopAsync %.2f ms, send ended after %.0f ms (ended %d), window-thread getters %.2f ms\n", stuck.stopMs, stuck.endMs, stuck.ended, stuck.uiMs);
    CHECK(stuck.stopMs < 16);
    CHECK(stuck.ended);
    CHECK(stuck.endMs < 1000);
    CHECK(stuck.uiMs < 16);

    }
    printf(fails ? "FAILED: %d\n" : "OK\n", fails);
    return fails ? 1 : 0;
}
