// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KAAL-Lite push to talk: LiteTx (idle = exact zeros; PTT on = a signal that LiteLane decodes with the voice and the callsign; PTT off = the end
// marker, then zeros again) and a typed text burst while idle.
#include "lite_lane.h"
#include "lite_tx.h"
#include "kaalm_tx.h"
#include "audio_source.h"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>
#include <cmath>
#include <cstdio>
using namespace kaalapp;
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
static bool allZero(const std::vector<std::complex<float>>& x, size_t a, size_t b) { for (size_t i = a; i < b && i < x.size(); i++) if (x[i] != std::complex<float>(0, 0)) return false; return true; }

// the microphone of the controller test: a vowel-like sound, mono, 48 kHz
class FakeMic : public IAudioSource {
public:
    std::vector<float> v = voice(48000 * 40);
    size_t at = 0;
    size_t read(float* x, size_t frames) override { for (size_t i = 0; i < frames; i++) x[i] = v[(at++) % v.size()]; return frames; }
    int sampleRate() const override { return 48000; }
    int channels() const override { return 1; }
};
// like the app's microphone: live, and silent until a broadcast starts it with beginLive()
class FakeLiveMic : public FakeMic {
public:
    bool on = false;
    size_t read(float* x, size_t frames) override { if (!on) { for (size_t i = 0; i < frames; i++) x[i] = 0; return frames; } return FakeMic::read(x, frames); }
    bool isLive() const override { return true; }
    void beginLive() override { on = true; }
};

int main() {
    LiteTx tx(true);
    tx.setCallsign("KAAL1");
    const size_t step = 4800;
    std::vector<std::complex<float>> all;
    auto run = [&](double sec, bool ptt, const std::vector<float>* mic, size_t& at) {
        tx.setPtt(ptt);
        for (size_t s = 0; s < (size_t)(sec * 48000); s += step) {
            const auto y = tx.step(step, mic ? mic->data() + at : nullptr);
            all.insert(all.end(), y.begin(), y.end());
            at += step;
        }
    };
    const std::vector<float> mic = voice(48000 * 12);
    size_t at = 0;
    run(3, false, nullptr, at);
    const size_t idleEnd = all.size();
    CHECK(allZero(all, 0, idleEnd), "idle is not zeros");
    CHECK(!tx.inOver(), "idle reports an over");
    at = 0;
    run(8, true, &mic, at);
    CHECK(tx.inOver(), "PTT held but no signal");
    const size_t held = all.size();
    run(8, false, nullptr, at);
    // the signal ended: zeros at the end of the tail
    CHECK(!tx.inOver(), "still in an over 8 s after release");
    CHECK(allZero(all, all.size() - 48000, all.size()), "not zeros after the end marker");
    double pk = 0; size_t nz = 0;
    for (size_t i = idleEnd; i < all.size(); i++) { pk = std::max(pk, (double)std::abs(all[i])); if (all[i] != std::complex<float>(0, 0)) nz++; }
    {   // the first block carries 0.5 s of slack: once the signal has started it never pauses before the over ends
        size_t first = idleEnd; while (first < all.size() && all[first] == std::complex<float>(0, 0)) first++;
        size_t run = 0, longest = 0;
        for (size_t i = first; i < held; i++) { if (all[i] == std::complex<float>(0, 0)) { run++; longest = std::max(longest, run); } else run = 0; }
        std::printf("signal starts %.2f s after PTT, longest pause inside it %.3f s\n", (double)(first - idleEnd) / 48000, longest / 48000.0);
        CHECK(longest < 4800, "the signal pauses for %.3f s inside the over", longest / 48000.0);
        CHECK((first - idleEnd) >= (size_t)(2.4 * 48000) && (first - idleEnd) <= 3 * 48000, "the signal starts %.2f s after PTT, not about 2.6 s (no slack before the first block)", (double)(first - idleEnd) / 48000);
    }
    std::printf("peak %.3f, signal %.1f s\n", pk, nz / 48000.0);
    CHECK(pk > 0.05 && pk < 1.0, "peak %.3f", pk);
    CHECK(nz > 8 * 48000 && held > idleEnd, "signal length %.1f s", nz / 48000.0);

    LiteLane lane;
    lane.configure(48000);
    lane.keepVoice(true);
    lane.setPlay(0.5f, true, true, nullptr);
    uint32_t r = 12345;
    for (size_t o = 0; o < all.size(); o += 4096) {
        std::vector<std::complex<float>> b(all.begin() + (long)o, all.begin() + (long)std::min(all.size(), o + 4096));
        for (auto& v : b) { r = r * 1664525u + 1013904223u; const float a = ((r >> 8) / 16777216.f - 0.5f) * 0.001f; v += std::complex<float>(a, -a); }
        lane.feed(b.data(), b.size());
    }
    const LiteView v = lane.view();
    std::printf("heard: on %d speed %s callsign '%s' overs %d snr %.0f\n", v.on, v.speed.c_str(), v.callsign.c_str(), v.overs, (double)v.snrDb);
    CHECK(v.on && v.speed == "Far" && v.callsign == "KAAL1" && v.overs == 1 && !v.receiving, "the over was not heard");
    const std::vector<int16_t> pcm = lane.takeVoice();
    double e = 0; for (int16_t x : pcm) e += (double)x * x;
    CHECK(pcm.size() >= 8 * 8000 && std::sqrt(e / pcm.size()) > 300, "voice %zu samples, rms %.0f", pcm.size(), pcm.empty() ? 0.0 : std::sqrt(e / pcm.size()));

    // a text typed while idle goes as a burst, and the tail is zeros again
    LiteTx t2(true);
    t2.setCallsign("KAAL2");
    t2.sendText("Hello from the burst.");
    std::vector<std::complex<float>> b2;
    for (int i = 0; i < 40; i++) { const auto y = t2.step(step, nullptr); b2.insert(b2.end(), y.begin(), y.end()); }
    CHECK(!allZero(b2, 0, b2.size()) && allZero(b2, b2.size() - 24000, b2.size()), "text burst shape");
    LiteLane l2;
    l2.configure(48000);
    l2.setPlay(0.5f, true, true, nullptr);
    b2.resize(b2.size() + 48000);
    for (size_t o = 0; o < b2.size(); o += 4096) l2.feed(&b2[o], std::min<size_t>(4096, b2.size() - o));
    const LiteView w = l2.view();
    CHECK(w.callsign == "KAAL2" && w.text == "Hello from the burst.", "burst text '%s' '%s'", w.callsign.c_str(), w.text.c_str());
    {   // what /api/talk and the Hold to talk button do: setTalking() on the controller, to a WAV file. Idle first, talking from 2 to 8 s, then idle.
        namespace fs = std::filesystem;
        const fs::path dir = fs::temp_directory_path() / ("kaal_lite_ctl_" + std::to_string((long)std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(dir);
        KaalmTxConfig c;
        c.kind = TxKind::KaalLite;
        c.liteFar = true;
        c.slot[0].callsign = "KAAL3";
        c.slot[0].name = "Lite";
        c.mic = std::make_shared<FakeLiveMic>();
        c.toWav = true;
        c.wavPath = (dir / "out.wav").string();
        c.seconds = 16;
        KaalmTxController ctl;
        float micPeak = 0;
        c.beforeSegment = [&ctl, &micPeak](double t) { ctl.setTalking(t >= 2 && t < 8); micPeak = std::max(micPeak, ctl.liteMicLevel()); };
        std::string err;
        const bool started = ctl.start(c, err);
        CHECK(started, "start: %s", err.c_str());
        for (int i = 0; started && i < 1200 && ctl.running(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        std::ifstream f(c.wavPath, std::ios::binary);
        f.seekg(44);
        std::vector<std::complex<float>> x;
        for (int16_t a, b; f.read((char*)&a, 2) && f.read((char*)&b, 2);) x.push_back({a / 32768.f, b / 32768.f});
        f.close();
        fs::remove_all(dir);
        CHECK(x.size() >= 15 * 48000, "wav of %zu samples", x.size());
        CHECK(allZero(x, 0, 2 * 48000), "not silent before the button");
        CHECK(!allZero(x, 3 * 48000, 8 * 48000), "nothing sent while talking");
        CHECK(micPeak > 0.1f, "the microphone gave nothing (peak %.3f): a live input must be started", micPeak);
        LiteLane l3;
        l3.configure(48000);
        l3.keepVoice(true);
        l3.setPlay(0.5f, true, true, nullptr);
        for (size_t o = 0; o < x.size(); o += 4096) l3.feed(&x[o], std::min<size_t>(4096, x.size() - o));
        const LiteView u = l3.view();
        const std::vector<int16_t> pcm3 = l3.takeVoice();
        CHECK(u.on && u.callsign == "KAAL3" && u.overs == 1, "controller over: on %d callsign '%s' overs %d", u.on, u.callsign.c_str(), u.overs);
        CHECK(pcm3.size() >= 5 * 8000, "controller voice %zu samples", pcm3.size());
    }
    if (fails) { std::printf("%d FAILED\n", fails); return 1; }
    std::printf("all good\n");
    return 0;
}
