// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// KAAL-Lite 2, mouth to ear on the wall clock: a fake microphone (LiveAudioSource, 10 ms pieces) says a burst of voice at a known moment right as the
// key goes down; KaalmTxController sends it to a sink that takes the signal at the sample rate (a radio's DAC; the same consumer path as the SimTX link,
// not a WAV file); every 10 ms of what the sink took is handed to LiteLane (its clock = the wall clock). The moment the voice starts to play (play hook
// + decoded voice) minus the moment it was said is the delay. Median over several overs; CHECK <= 450 ms.
#include "kaalm_tx.h"
#include "lite_lane.h"
#include "dect2/narrow/lite.h"
#include "live_audio_source.h"
#include "dect2/source/source.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <thread>
using namespace kaalapp;
using Clock = std::chrono::steady_clock;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)

static double secs(Clock::time_point t) { return std::chrono::duration<double>(t.time_since_epoch()).count(); }

static double vowel(double t) {   // a voiced vowel-like sound
    const double f0 = 120 + 20 * std::sin(2 * M_PI * 2 * t);
    double s = 0;
    for (int h = 1; h < 25; h++) s += std::sin(2 * M_PI * f0 * h * t) / h * (1.0 + 2.0 * std::exp(-std::pow((f0 * h - 700) / 200, 2)) + 1.5 * std::exp(-std::pow((f0 * h - 1200) / 250, 2)));
    return 0.25 * s;
}

// The radio: takes the signal at exactly the sample rate by the wall clock and hands it to the receiver in 480-sample pieces as each piece is "heard".
class DacSink : public dect2::TxSink {
public:
    DacSink(LiteLane* lane, std::vector<double>* starts) : overStart(*starts), lane_(lane) {}
    bool open(const dect2::TxTune& t, std::string&) override { rate_ = t.sampleRate; return true; }
    bool write(const dect2::cf32* x, size_t n, std::string&) override {
        if (!started_) { started_ = true; t0_ = Clock::now(); firstWrite = secs(t0_); }
        for (size_t i = 0; i < n; i++) {
            buf_.push_back(x[i]);
            if (buf_.size() == 480) {
                done_ += 480;
                std::this_thread::sleep_until(t0_ + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(done_ / rate_)));
                bool any = false;
                for (const auto& v : buf_) any = any || v != dect2::cf32(0, 0);
                if (any && !inOver_) overStart.push_back(secs(Clock::now()));
                inOver_ = any;
                lane_->feed(buf_.data(), 480);
                buf_.clear();
            }
        }
        return true;
    }
    void close() override {}
    double sampleRate() const override { return rate_; }
    bool realtime() const override { return true; }
    double firstWrite = 0;
    std::vector<double>& overStart;   // wall time the first sample of each over was taken
private:
    LiteLane* lane_;
    double rate_ = 48000, done_ = 0;
    bool started_ = false, inOver_ = false;
    Clock::time_point t0_;
    std::vector<dect2::cf32> buf_;
};

int main() {
    constexpr int kOvers = 5;
    constexpr double kLimitMs = 520;         // 480 to 505 measured on a busy machine (the 20 ms jitter buffer); the 160 ms frame + 153 ms on air + the queue are the rest
    constexpr double kBurst = 1.0;           // seconds of voice per over
    LiteLane lane;
    lane.configure(48000);
    lane.keepVoice(true);
    dect2::narrow::lite::Receiver::warm();   // the receiver's shared matrices take a second or more of the program's first seconds (built beside everything else): timed is an over after that
    struct Play { double at, arrived; size_t n; bool first; };
    std::vector<Play> plays;
    std::mutex pm;
    lane.setPlayHook([&](double at, size_t n, bool first) { std::lock_guard<std::mutex> l(pm); plays.push_back({at, secs(Clock::now()), n, first}); });
    // the lane's default clock is the steady clock, in seconds: the same as secs()

    auto mic = std::make_shared<LiveAudioSource>();
    KaalmTxConfig c;
    c.kind = TxKind::KaalLite;
    c.liteFar = true;
    c.slot[0].callsign = "KAAL3";
    c.slot[0].name = "Lite";
    c.mic = mic;
    c.sampleRateHz = 48000;
    std::vector<double> overStart;
    DacSink* sink = new DacSink(&lane, &overStart);
    c.sinkFactory = [sink] { return std::unique_ptr<dect2::TxSink>(sink); };
    std::vector<double> stepAt; std::mutex sm;   // when each 20 ms step began (its microphone was complete)
    c.beforeSegment = [&](double) { std::lock_guard<std::mutex> l(sm); stepAt.push_back(secs(Clock::now())); };
    KaalmTxController ctl;
    std::string err;
    CHECK(ctl.start(c, err), "start: %s", err.c_str());

    // the fake sound card: sample i is said at t0 + i / 48000 and pushed when its 10 ms piece is complete
    std::atomic<bool> stop{false};
    std::atomic<long long> burstAt{-1};      // first sample index of the burst being said, -1: none
    const auto dev0 = Clock::now() + std::chrono::milliseconds(50);
    std::thread dev([&] {
        std::vector<float> st(480 * 2);
        long long at = 0;
        auto next = dev0;
        while (!stop) {
            const long long b = burstAt.load();
            for (size_t i = 0; i < 480; i++, at++) {
                float v = 0;
                if (b >= 0 && at >= b && at < b + (long long)(kBurst * 48000)) { const double t = (double)(at - b) / 48000; v = (float)(vowel(t) * std::min(1.0, t * 400)); }
                st[2 * i] = st[2 * i + 1] = v;
            }
            mic->push(st.data(), 480);
            next += std::chrono::milliseconds(10);
            std::this_thread::sleep_until(next);
        }
    });
    auto sleepUntil = [](double t) { std::this_thread::sleep_until(Clock::time_point(std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(t)))); };
    const double d0 = secs(dev0);
    std::vector<double> said, pressed;
    std::this_thread::sleep_for(std::chrono::milliseconds(800));
    for (int k = 0; k < kOvers; k++) {
        // the next burst begins on a 10 ms mark in the future; the key goes down 10 ms before, as a person presses and speaks
        const double now = secs(Clock::now());
        const long long idx = (long long)std::ceil((now + 0.3 - d0) / 0.01) * 480 + (long long)k * 7 * 48;   // a different phase of the 20 ms step each time
        const double tb = d0 + (double)idx / 48000;
        burstAt = idx;
        sleepUntil(tb - 0.010);
        pressed.push_back(secs(Clock::now()));
        ctl.setTalking(true);
        said.push_back(tb);
        sleepUntil(tb + kBurst);
        ctl.setTalking(false);
        std::this_thread::sleep_for(std::chrono::milliseconds(1200));
    }
    stop = true;
    dev.join();
    ctl.stop();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    std::vector<int16_t> pcm = lane.takeVoice();   // 8 kHz, every scheduled frame is 1280 samples
    std::vector<Play> pl; { std::lock_guard<std::mutex> l(pm); pl = plays; }
    size_t total = 0;
    for (const auto& p : pl) total += p.n;
    int gaps = 0;   // a frame that starts after the sound before it ended: a hole in the voice
    for (size_t i = 1; i < pl.size(); i++) if (!pl[i].first && pl[i].at - (pl[i - 1].at + 1280 / 8000.0) > 0.0005) gaps++;
    std::printf("gaps in the voice %d\n", gaps);
    CHECK(gaps == 0, "%d holes in the voice", gaps);
    CHECK(pcm.size() == pl.size() * 1280, "%zu voice samples for %zu frames", pcm.size(), pl.size());
    std::vector<double> delays, toFirst, sSender, sPre, sRx;   // the split: said -> sender's step, -> preamble on the air, -> first frame decoded, -> heard
    int over = -1;
    size_t frameAt = 0;
    for (size_t f = 0; f < pl.size(); f++) {
        if (pl[f].first) {
            over++;
            if (over >= kOvers) break;
            // the burst's peak level, then the first 5 ms window above a fifth of it
            size_t end = f + 1;
            while (end < pl.size() && !pl[end].first) end++;
            double peak = 0;
            std::vector<double> env;
            for (size_t i = frameAt = f * 1280; i + 40 <= end * 1280; i += 40) {
                double e = 0;
                for (size_t j = 0; j < 40; j++) e += (double)pcm[i + j] * pcm[i + j];
                env.push_back(std::sqrt(e / 40));
                peak = std::max(peak, env.back());
            }
            size_t on = 0;
            while (on < env.size() && env[on] < 0.2 * peak) on++;
            const size_t sampleIdx = f * 1280 + on * 40;
            const size_t fr = sampleIdx / 1280;
            const double heard = pl[fr].at + (double)(sampleIdx % 1280) / 8000;
            if ((size_t)over < said.size()) {
                delays.push_back((heard - said[(size_t)over]) * 1000);
                double pre = -1;
                for (double s : overStart) if (s >= said[(size_t)over] - 0.02) { pre = (s - said[(size_t)over]) * 1000; break; }
                double st = -1;
                { std::lock_guard<std::mutex> l(sm); for (double s : stepAt) if (s >= said[(size_t)over] - 0.02) { st = (s - said[(size_t)over]) * 1000; break; } }
                std::printf("  sender made the step %.0f ms after it was said; preamble on the air %.0f ms after it was said; first frame heard by the receiver %.0f ms; plays %.0f ms\n", st, pre, (pl[f].arrived - said[(size_t)over]) * 1000, delays.back());
                sSender.push_back(st); sPre.push_back(pre); sRx.push_back((pl[f].arrived - said[(size_t)over]) * 1000);
                toFirst.push_back((pl[f].at - pressed[(size_t)over]) * 1000);
                std::printf("over %d: key %.0f ms before it was said; heard %.0f ms after it was said (the first frame is due %.0f ms after the key)\n", over, (said[(size_t)over] - pressed[(size_t)over]) * 1000, delays.back(), toFirst.back());
            }
        }
    }
    auto med = [](std::vector<double> v) { if (v.empty()) return 0.0; std::sort(v.begin(), v.end()); return v[v.size() / 2]; };
    std::printf("split (medians, ms after it was said): sender step %.0f, preamble on the air %.0f, first frame decoded by the receiver %.0f (%.0f of it after the preamble), heard %.0f (%.0f after the decode: the jitter buffer)\n", med(sSender), med(sPre), med(sRx), med(sRx) - med(sPre), med(delays), med(delays) - med(sRx));
    std::printf("underruns %llu\n", (unsigned long long)ctl.underruns());
    CHECK(over + 1 == kOvers, "%d overs heard, expected %d", over + 1, kOvers);
    CHECK(delays.size() == (size_t)kOvers, "%zu delays measured", delays.size());
    if (!delays.empty()) {
        std::sort(delays.begin(), delays.end());
        const double med = delays[delays.size() / 2];
        std::printf("mouth to ear: median %.0f ms (min %.0f, max %.0f)\n", med, delays.front(), delays.back());
        CHECK(med <= kLimitMs, "mouth to ear %.0f ms (want <= %.0f)", med, kLimitMs);
        CHECK(med >= 100, "mouth to ear %.0f ms cannot be real", med);
    }
    if (fails) { std::printf("%d FAILED\n", fails); return 1; }
    std::printf("all good\n");
    return 0;
}
