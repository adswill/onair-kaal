// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// A live input on air: a fake device delivers audio in real time, the sender takes it in real time. Nothing may be dropped, and no silence
// may be inserted. (The transmitter once asked a live input for a whole 29 s segment at once: silence went out and the input overflowed.)
#include "kaalm_tx.h"
#include "live_audio_source.h"
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <thread>
#include <vector>

using namespace kaalapp;
using Clock = std::chrono::steady_clock;

class PacedSink : public dect2::TxSink {
public:
    bool open(const dect2::TxTune& t, std::string&) override { rate = t.sampleRate; next = Clock::now(); return true; }
    bool write(const dect2::cf32*, size_t n, std::string&) override {
        next += std::chrono::nanoseconds((long long)(1e9 * (double)n / rate));
        std::this_thread::sleep_until(next);
        return true;
    }
    void close() override {}
    double sampleRate() const override { return rate; }
    bool realtime() const override { return true; }
    double rate = 48000;
    Clock::time_point next;
};

int main() {
    auto src = std::make_shared<LiveAudioSource>();
    src->setInputRate(48000);
    std::atomic<bool> stop{false};
    std::thread device([&] {
        std::vector<float> b(2 * 480);
        auto next = Clock::now();
        size_t at = 0;
        while (!stop) {
            for (size_t i = 0; i < 480; i++, at++) b[i * 2] = b[i * 2 + 1] = 0.3f * (float)std::sin(2 * M_PI * 440 * (double)at / 48000);
            src->push(b.data(), 480);
            next += std::chrono::milliseconds(10);
            std::this_thread::sleep_until(next);
        }
    });
    KaalmTxConfig c;
    c.profile = dect2::kaalm::widthProfileId(1, 1, dect2::kaalm::SignalVariant::Strong);
    c.slot[0].source = src;
    c.sampleRateHz = 48000;
    c.sinkFactory = [] { return std::unique_ptr<dect2::TxSink>(new PacedSink()); };
    KaalmTxController ctl;
    std::string err;
    int fails = 0;
    if (!ctl.start(c, err)) { printf("FAIL start: %s\n", err.c_str()); fails++; }
    std::this_thread::sleep_for(std::chrono::seconds(26));
    const uint64_t dropped = src->overruns(), silent = src->silenceFrames(), under = ctl.underruns();
    ctl.stop();
    stop = true;
    device.join();
    printf("26 s on air: %llu input frames dropped, %llu frames of silence inserted, %llu gaps in the output\n",
           (unsigned long long)dropped, (unsigned long long)silent, (unsigned long long)under);
    if (dropped) { printf("FAIL input dropped\n"); fails++; }
    if (silent) { printf("FAIL silence inserted\n"); fails++; }
    if (under) { printf("FAIL output gaps\n"); fails++; }
    printf(fails ? "FAILED\n" : "ok\n");
    return fails ? 1 : 0;
}
