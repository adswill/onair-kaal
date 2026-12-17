// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// The shared pool in the app: three services of 72 kbit/s that play music in stereo go out in one pool of bytes (Share bytes between services),
// at least 10 % narrower; the app's receiver of the id finds it by itself and plays each service, a tone of its own, clean. A data or mono service,
// the old signal, the weak signal or the setting off: the plain signal. The setting is on by default and kept.
#include "kaalm_rx.h"
#include "kaalm_tx.h"
#include "kaalm_tx_settings.h"
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <thread>
#include <vector>

using namespace kaalapp;
using namespace dect2::kaalm;
using cf32 = dect2::cf32;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)
constexpr double kPi = 3.14159265358979323846;

class Tone : public IAudioSource {   // stereo, a tone and a little of its octave
public:
    explicit Tone(double hz) : hz_(hz) {}
    size_t read(float* x, size_t frames) override {
        for (size_t i = 0; i < frames; i++, n_++) {
            const double t = (double)n_ / 48000;
            x[2 * i] = x[2 * i + 1] = (float)(0.3 * std::sin(2 * kPi * hz_ * t) + 0.05 * std::sin(4 * kPi * hz_ * t));
        }
        return frames;
    }
    int sampleRate() const override { return 48000; }
    int channels() const override { return 2; }
private:
    double hz_; uint64_t n_ = 0;
};
class Keep : public dect2::TxSink {
public:
    explicit Keep(std::vector<cf32>* o) : o_(o) {}
    bool open(const dect2::TxTune& t, std::string&) override { rate_ = t.sampleRate; return true; }
    bool write(const cf32* x, size_t n, std::string&) override { o_->insert(o_->end(), x, x + n); return true; }
    void close() override {}
    double sampleRate() const override { return rate_; }
    bool realtime() const override { return false; }
private:
    std::vector<cf32>* o_; double rate_ = 0;
};
static double level(const std::vector<float>& m, size_t from, size_t n, double hz) {   // mono at 48 kHz
    std::complex<double> s = 0;
    for (size_t i = 0; i < n; i++) s += (double)m[from + i] * std::polar(1.0, -2 * kPi * hz * (double)i / 48000);
    return 2 * std::abs(s) / (double)n;
}

int main() {
    const double hz[3] = {440, 1000, 2500};
    const ProfileId id = widthProfileId(3, 0, SignalVariant::Strong);
    KaalmTxConfig c;
    c.profile = id; c.oldSignal = false; c.protection = 2; c.slotB = true;
    for (int i = 0; i < 3; i++) { c.slot[i].source = std::make_shared<Tone>(hz[i]); c.slot[i].name = "Pool " + std::to_string(i + 1); }
    {   // when it is sent
        KaalmTxSettings s;
        CHECK(s.sharePool && KaalmTxSettings::parse(s.text()).sharePool, "on by default");
        s.sharePool = false;
        CHECK(!KaalmTxSettings::parse(s.text()).sharePool, "kept off");
        CHECK(c.sharePool && kaalmPoolFits(c) && kaalmSignal(c).level == ProtectionLevel::StrongPool, "three music services: the pool");
        CHECK(kaalmSignal(c).widthHz() <= 0.9 * kaalmSignal(id, false, 2).widthHz(), "%.1f kHz against %.1f kHz", kaalmSignal(c).widthHz() / 1000, kaalmSignal(id, false, 2).widthHz() / 1000);
        CHECK(!kaalmPoolText(id).empty(), "the hint");
        KaalmTxConfig d = c; d.sharePool = false; CHECK(kaalmSignal(d).level != ProtectionLevel::StrongPool, "off");
        d = c; d.slot[1].mono = true; CHECK(!kaalmPoolFits(d), "a mono service");
        d = c; d.slot[2].data = std::make_shared<DataPacker>(); CHECK(!kaalmPoolFits(d), "a data service");
        d = c; d.slot[2].source.reset(); CHECK(!kaalmPoolFits(d), "a silent service");
        d = c; d.oldSignal = true; CHECK(!kaalmPoolFits(d), "the old signal");
        d = c; d.protection = 4; CHECK(!kaalmPoolFits(d), "the weak signal");
        d = c; d.profile = widthProfileId(3, 1, SignalVariant::Strong); CHECK(!kaalmPoolFits(d), "32 kbit/s");
    }
    std::vector<cf32> q;
    c.seconds = 14; c.segmentSuperframes = 4; c.sampleRateHz = 96000; c.level = 0.5f;
    c.sinkFactory = [&q] { return std::unique_ptr<dect2::TxSink>(new Keep(&q)); };
    KaalmTxController tx;
    std::string err;
    CHECK(tx.start(c, err), "start: %s", err.c_str());
    while (tx.running()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    tx.stop();
    std::printf("sent %.1f s, occupies %.1f kHz, %s\n", (double)q.size() / 96000, tx.occupiedHz() / 1000, tx.lastError().c_str());
    CHECK(std::fabs(tx.occupiedHz() - kaalmSignal(c).widthHz()) < 50, "occupied %.0f Hz", tx.occupiedHz());
    for (int s = 0; s < 3; s++) {
        KaalmRx rx(id);
        rx.configure(96000);
        rx.setSilent(true);
        rx.setPlaySlot(s);
        std::vector<float> pcm;   // mono
        rx.setAudioTap([&](const int16_t* x, size_t n) { for (size_t i = 0; i < n; i++) pcm.push_back((float)x[i] / 32768); });   // the tap is mono
        for (size_t at = 0; at < q.size(); at += 9600) rx.feed(&q[at], std::min<size_t>(9600, q.size() - at));
        const KaalmRxView v = rx.view();
        const size_t n = 48000;
        double mine = 0, other = 0;
        if (pcm.size() > 3 * n) {
            const size_t from = pcm.size() - 2 * n;
            mine = level(pcm, from, n, hz[s]);
            for (int o = 0; o < 3; o++) if (o != s) other = std::max(other, level(pcm, from, n, hz[o]));
        }
        std::printf("service %d: %s, level \"%s\", %.1f s of sound, its tone %.3f, the others %.4f\n", s + 1, v.profileName.c_str(), v.levelName.c_str(), (double)pcm.size() / 48000, mine, other);
        CHECK(v.levelName == "strong, shared", "service %d: level \"%s\"", s + 1, v.levelName.c_str());
        CHECK(mine > 0.2 && other < 0.01, "service %d: its tone %.3f, the others %.4f", s + 1, mine, other);
    }
    if (fails) { std::printf("%d FAILED\n", fails); return 1; }
    std::printf("OK\n");
    return 0;
}
