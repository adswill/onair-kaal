// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// KAAL-Lite "Fading HF" through the app: KaalmTxController (liteHf, a live microphone, to a WAV file) -> AutoReceiver in KAAL-Lite mode. The over is heard
// with the speed "Fading HF", the callsign and the voice (played once: only the active receiver plays). The low-delay speed (Far) is still heard by
// the same receiver, with its own name. A noise-only stream shows nothing.
#include "auto_rx.h"
#include "kaalm_tx.h"
#include "audio_source.h"
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <thread>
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


static std::vector<std::complex<float>> send(bool hf, bool far, const char* call) {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / ("kaal_lite_hf_" + std::to_string((long)std::chrono::steady_clock::now().time_since_epoch().count()) + (hf ? "h" : "l"));
    fs::create_directories(dir);
    KaalmTxConfig c;
    c.kind = TxKind::KaalLite;
    c.liteHf = hf;
    c.liteFar = far;
    c.slot[0].callsign = call;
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
    CHECK(micPeak > 0.1f, "the microphone gave nothing (peak %.3f)", micPeak);
    return x;
}

struct Heard { AutoView v; size_t audio = 0; double rms = 0; };
static Heard listen(std::vector<std::complex<float>> x, bool async) {
    AutoReceiver rx;
    rx.setSilent(true);
    rx.setMode(11);
    rx.setAsync(async);
    size_t n = 0; double e = 0;
    rx.setAudioTap([&](const int16_t* p, size_t k) { n += k; for (size_t i = 0; i < k; i++) e += (double)p[i] * p[i]; });
    rx.configure(48000);
    uint32_t r = 12345;
    for (auto& v : x) { r = r * 1664525u + 1013904223u; const float a = ((r >> 8) / 16777216.f - 0.5f) * 0.001f; v += std::complex<float>(a, -a); }
    x.resize(x.size() + 48000 * 3);
    for (size_t at = 0; at < x.size(); at += 4096) rx.feed(&x[at], std::min<size_t>(4096, x.size() - at));
    rx.flush();
    return {rx.view(), n, n ? std::sqrt(e / n) : 0.0};
}

int main() {
    for (bool async : {false, true}) {
        const Heard h = listen(send(true, true, "KAAL7"), async);
        std::printf("Fading HF (async %d): on %d format '%s' callsign '%s' overs %d, voice %zu samples rms %.0f\n", async, h.v.lite.on, h.v.format.c_str(), h.v.callsign.c_str(), h.v.lite.overs, h.audio, h.rms);
        CHECK(h.v.lite.on && h.v.lite.speed == "Fading HF" && h.v.format == "KAAL-Lite, Fading HF", "speed '%s' format '%s'", h.v.lite.speed.c_str(), h.v.format.c_str());
        CHECK(h.v.callsign == "KAAL7" && h.v.lite.overs == 1, "callsign '%s' overs %d", h.v.callsign.c_str(), h.v.lite.overs);
        CHECK(h.audio >= 5 * 48000 && h.audio <= 12 * 48000 && h.rms > 300, "voice %zu samples (6 s sent, padded to whole 2.16 s blocks; the other receiver may add concealed silence before the first good block), rms %.0f", h.audio, h.rms);
    }
    {   // the low-delay speed is still heard by the same receiver
        const Heard h = listen(send(false, true, "KAAL8"), false);
        std::printf("Far: on %d format '%s' callsign '%s' overs %d, voice %zu samples rms %.0f\n", h.v.lite.on, h.v.format.c_str(), h.v.callsign.c_str(), h.v.lite.overs, h.audio, h.rms);
        CHECK(h.v.lite.on && h.v.lite.speed == "Far" && h.v.callsign == "KAAL8" && h.v.lite.overs == 1, "speed '%s' callsign '%s' overs %d", h.v.lite.speed.c_str(), h.v.callsign.c_str(), h.v.lite.overs);
        CHECK(h.audio >= 5 * 48000 && h.audio <= 9 * 48000 && h.rms > 300, "voice %zu samples, rms %.0f", h.audio, h.rms);
    }
    {   // no signal: nothing shown
        std::vector<std::complex<float>> z(48000 * 20);
        const auto t0 = std::chrono::steady_clock::now();
        const Heard h = listen(z, false);
        const double cpu = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() / 23.0;   // 23 s of input
        std::printf("both receivers on 23 s of idle input: %.1f %% of one core\n", 100 * cpu);
        CHECK(!h.v.lite.on && h.audio == 0, "noise only: on %d audio %zu", h.v.lite.on, h.audio);
        CHECK(cpu < 0.15, "both receivers take %.1f %% of a core on an idle input", 100 * cpu);
    }
    if (fails) { std::printf("%d FAILED\n", fails); return 1; }
    std::printf("all good\n");
    return 0;
}
