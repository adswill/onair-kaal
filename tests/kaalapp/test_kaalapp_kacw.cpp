// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KACW through the app: KaalmTxController sends a text as Morse, Ear and Machine to a WAV (odd pitches, speeds), AutoReceiver in the KACW mode
// gets each back with noise, with and without its own thread; Automatic mode shows nothing; "once" ends the run early; settings round trip.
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
static const std::string kText = "CQ CQ DE LY1KA";

static std::vector<dect2::cf32> send(int mode, int wpm, int pitch, bool repeat, double sec) {
    const std::filesystem::path p = std::filesystem::temp_directory_path() / ("kacw_app_" + std::to_string((long)std::chrono::steady_clock::now().time_since_epoch().count()) + ".wav");
    KaalmTxController tx;
    KaalmTxConfig c;
    c.kind = TxKind::Kacw; c.kacwMode = mode; c.kacwWpm = wpm; c.kacwPitch = pitch; c.kacwRepeat = repeat;
    c.toWav = true; c.wavPath = p.string(); c.seconds = sec;
    c.slot[0].callsign = "LY1KA";
    std::string err;
    CHECK(!tx.start(c, err) && !err.empty(), "started with nothing to send");
    tx.setHfText("cq cq de ly1ka");
    CHECK(tx.start(c, err), "start: %s", err.c_str());
    for (int i = 0; i < 3000 && tx.running(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    tx.stop();
    CHECK(std::fabs(tx.occupiedHz() - 2700) < 1, "width %.0f", tx.occupiedHz());
    std::ifstream f(p, std::ios::binary);
    const std::vector<char> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    f.close();
    std::error_code ec; std::filesystem::remove(p, ec);
    std::vector<dect2::cf32> iq;
    for (size_t at = 44; at + 4 <= b.size(); at += 4) { int16_t s[2]; std::memcpy(s, &b[at], 4); iq.emplace_back(s[0] / 32768.f, s[1] / 32768.f); }
    return iq;
}
static AutoView hear(std::vector<dect2::cf32> x, int mode, bool async) {
    std::mt19937 g(2); std::normal_distribution<float> nd(0, 0.02f);
    for (auto& v : x) v += dect2::cf32(nd(g), nd(g));
    AutoReceiver rx;
    rx.setSilent(true);
    rx.setMode(mode);
    rx.setAsync(async);
    rx.configure(48000);
    for (size_t at = 0; at < x.size(); at += 4096) { rx.feed(&x[at], std::min<size_t>(4096, x.size() - at)); if (async && at % (4096 * 64) == 0) rx.flush(); }
    rx.flush();
    return rx.view();
}

int main() {
    KaalmTxSettings s;
    s.kind = 12; s.kacwMode = 2; s.kacwWpm = 25; s.kacwPitch = 1500; s.kacwRepeat = false;
    const KaalmTxSettings t = KaalmTxSettings::parse(s.text());
    CHECK(t.kind == 12 && t.kacwMode == 2 && t.kacwWpm == 25 && t.kacwPitch == 1500 && !t.kacwRepeat, "settings");

    const auto morse = send(0, 20, 1100, true, 40), ear = send(1, 15, 900, true, 40), mach = send(2, 20, 1400, true, 40);
    CHECK(morse.size() > 39 * 48000 && ear.size() > 39 * 48000 && mach.size() > 39 * 48000, "WAV lengths %zu %zu %zu", morse.size(), ear.size(), mach.size());
    for (bool async : {false, true}) {
        const AutoView m = hear(morse, 12, async), e = hear(ear, 12, async), c = hear(mach, 12, async);
        std::printf("async %d: morse '%s' ear '%s' machine %zu '%s'\n", async, m.kacw.morse.c_str(), e.kacw.ear.c_str(), c.kacw.machine.size(), c.kacw.machine.empty() ? "" : c.kacw.machine[0].c_str());
        CHECK(m.kacw.morse.find(kText) != std::string::npos && m.kacw.tones == 1 && std::fabs(m.kacw.pitchHz - 1100) < 15, "morse: '%s' at %.0f Hz", m.kacw.morse.c_str(), m.kacw.pitchHz);
        CHECK(e.kacw.ear.find(kText) != std::string::npos && e.kacw.tones == 2 && std::fabs(e.kacw.pitchHz - 900) < 15, "ear: '%s' at %.0f Hz", e.kacw.ear.c_str(), e.kacw.pitchHz);
        CHECK(!c.kacw.machine.empty() && c.kacw.machine[0] == "LY1KA: " + kText, "machine: %zu frames", c.kacw.machine.size());
    }
    {   // Automatic mode does not look for KACW; noise alone shows nothing
        const AutoView a = hear(morse, 0, false);
        CHECK(a.kacw.morse.empty() && !a.kacw.on, "automatic mode decoded KACW");
        const AutoView n = hear(std::vector<dect2::cf32>(30 * 48000), 12, false);
        CHECK(n.kacw.morse.empty() && n.kacw.ear.empty() && n.kacw.machine.empty(), "noise was taken for KACW");
    }
    {   // once: the run ends by itself, long before its 40 s
        const auto once = send(0, 20, 700, false, 40);
        CHECK(once.size() < 20 * 48000 && once.size() > 3 * 48000, "once is %.1f s", once.size() / 48000.0);
    }
    if (fails) { std::printf("%d FAILED\n", fails); return 1; }
    std::printf("all good\n");
    return 0;
}
