// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KAAL-HF through the app: KaalmTxController sends a message and a file to a WAV, AutoReceiver gets both back with noise, tuned as for USB (a
// little off) and tuned to the middle of the signal, tuned in late, with and without its own thread; the result stays after the signal ends;
// noise alone shows nothing. The signal stays inside 300 .. 3000 Hz.
#include "auto_rx.h"
#include "kaalm_tx.h"
#include "kaalm_tx_settings.h"
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <thread>
using namespace kaalapp;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)
constexpr double kPi = 3.14159265358979323846;
static const std::string kText = "KAAL-HF on the air.\nL\xc4\x97tas bet aiskus.";
static std::vector<uint8_t> fileData() { std::vector<uint8_t> d; std::mt19937 g(4); for (int i = 0; i < 2500; i++) d.push_back((uint8_t)g()); return d; }

static std::vector<dect2::cf32> send(int speed, double sec) {
    const std::filesystem::path p = std::filesystem::temp_directory_path() / ("kaalhf_app_" + std::to_string((long)std::chrono::steady_clock::now().time_since_epoch().count()) + ".wav");
    KaalmTxController tx;
    KaalmTxConfig c;
    c.kind = TxKind::KaalHf; c.hfSpeed = speed; c.toWav = true; c.wavPath = p.string(); c.seconds = sec;
    c.slot[0].callsign = "KAAL1"; c.slot[0].name = "Test Radio";
    std::string err;
    CHECK(!tx.start(c, err) && !err.empty(), "started with nothing to send");
    tx.setHfText(kText);
    tx.setFile({"programme.pdf", fileData()});
    CHECK(tx.start(c, err), "start: %s", err.c_str());
    for (int i = 0; i < 3000 && tx.running(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    tx.stop();
    CHECK(std::fabs(tx.occupiedHz() - 2700) < 1, "width %.0f", tx.occupiedHz());
    CHECK(tx.hfRounds() > 1, "rounds %.2f", tx.hfRounds());
    std::ifstream f(p, std::ios::binary);
    const std::vector<char> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    f.close();
    std::error_code ec; std::filesystem::remove(p, ec);
    std::vector<dect2::cf32> iq;
    for (size_t at = 44; at + 4 <= b.size(); at += 4) { int16_t s[2]; std::memcpy(s, &b[at], 4); iq.emplace_back(s[0] / 32768.f, s[1] / 32768.f); }
    CHECK(std::fabs((double)iq.size() / 48000 - sec) < 0.1, "WAV length %.1f s", iq.size() / 48000.0);
    return iq;
}
// spectrum outside 300 .. 3000 Hz
static double outsideDb(const std::vector<dect2::cf32>& x) {
    const int N = 480;
    double in = 0, out = 0;
    for (size_t o = 0; o + N <= x.size(); o += 37 * N)
        for (int k = 0; k < N; k++) {
            std::complex<double> s = 0;
            for (int i = 0; i < N; i++) s += std::complex<double>(x[o + i]) * (0.5 - 0.5 * std::cos(2 * kPi * i / N)) * std::polar(1.0, -2 * kPi * k * i / N);
            const double hz = (k < N / 2 ? k : k - N) * 100.0;
            (hz >= 100 && hz <= 3200 ? in : out) += std::norm(s);
        }
    return 10 * std::log10(out / in);
}
static AutoView hear(std::vector<dect2::cf32> x, double shiftHz, bool async, double quietSec) {
    std::mt19937 g(2); std::normal_distribution<float> nd(0, 0.02f);
    for (size_t i = 0; i < x.size(); i++) x[i] *= std::polar(1.f, (float)std::fmod(2 * kPi * shiftHz * (double)i / 48000, 2 * kPi));
    x.resize(x.size() + (size_t)(quietSec * 48000));
    for (auto& v : x) v += dect2::cf32(nd(g), nd(g));
    AutoReceiver rx;
    rx.setSilent(true);
    rx.setAsync(async);
    rx.configure(48000);
    for (size_t at = 0; at < x.size(); at += 4096) { rx.feed(&x[at], std::min<size_t>(4096, x.size() - at)); if (async && at % (4096 * 64) == 0) rx.flush(); }
    rx.flush();
    const std::vector<dect2::cf32> z(48000);
    rx.feed(z.data(), z.size());
    return rx.view();
}

int main() {
    KaalmTxSettings s;
    s.kind = 5; s.hfSpeed = 2; s.hfText = "two\nlines";
    const KaalmTxSettings t = KaalmTxSettings::parse(s.text());
    CHECK(t.kind == 5 && t.hfSpeed == 2 && t.hfText == "two\nlines", "settings");

    const std::vector<dect2::cf32> sig = send(2, 60);
    const double o = outsideDb(sig);
    std::printf("outside the channel: %.1f dB\n", o);
    CHECK(o < -25, "outside the channel %.1f dB", o);
    auto check = [&](const char* what, const AutoView& v, bool present) {
        std::printf("%s: kind %d '%s' %s, %zu messages, file %zu bytes\n", what, (int)v.kind, v.stationName.c_str(), v.format.c_str(), v.hf.texts.size(), v.hf.file.data.size());
        CHECK(v.hf.texts.size() == 1 && v.hf.texts[0] == kText, "%s: the message", what);
        CHECK(v.hf.file.name == "programme.pdf" && v.hf.file.data == fileData(), "%s: the file", what);
        CHECK(!present || (v.kind == AutoKind::Music && v.stationName == "Test Radio" && v.callsign == "KAAL1" && v.profileText == "KAAL-HF" && v.hf.speed == "Normal"), "%s: the view", what);
        CHECK(present || v.kind == AutoKind::Searching, "%s: still shown as on air", what);
    };
    check("tuned as for USB, 25 Hz off", hear(sig, 25, false, 0), true);
    check("tuned to the middle, own thread", hear(sig, -1600, true, 0), true);
    check("tuned in after 12 s, gone for 70 s", hear({sig.begin() + 12 * 48000, sig.end()}, 0, false, 70), false);
    {
        const AutoView v = hear(std::vector<dect2::cf32>(60 * 48000), 0, false, 0);
        CHECK(v.kind == AutoKind::Searching && v.hf.texts.empty() && v.hf.need == 0, "noise was taken for KAAL-HF");
    }
    if (fails) { std::printf("%d FAILED\n", fails); return 1; }
    std::printf("all good\n");
    return 0;
}
