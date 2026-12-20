// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KASA through the app: the settings keep every KASA field; KaalmTxController sends a callsign, named values and a picture to a WAV; AutoReceiver
// (with its own thread too) gets the callsign, the values with their names and the picture back; Start refuses with nothing to send.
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

static std::vector<dect2::cf32> send(int speed, double sec, const KasaSend& d) {
    const std::filesystem::path p = std::filesystem::temp_directory_path() / ("kasa_app_" + std::to_string((long)std::chrono::steady_clock::now().time_since_epoch().count()) + ".wav");
    KaalmTxController tx;
    KaalmTxConfig c;
    c.kind = TxKind::Kasa; c.kasaSpeed = speed; c.toWav = true; c.wavPath = p.string(); c.seconds = sec;
    std::string err;
    CHECK(!tx.start(c, err) && !err.empty(), "started with nothing to send");
    tx.setKasa(d);
    CHECK(tx.start(c, err), "start: %s", err.c_str());
    for (int i = 0; i < 3000 && tx.running(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    tx.stop();
    CHECK(std::fabs(tx.occupiedHz() - kKasaWidthHz) < 1, "width %.0f", tx.occupiedHz());
    std::ifstream f(p, std::ios::binary);
    const std::vector<char> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    f.close();
    std::error_code ec; std::filesystem::remove(p, ec);
    std::vector<dect2::cf32> iq;
    for (size_t at = 44; at + 4 <= b.size(); at += 4) { int16_t s[2]; std::memcpy(s, &b[at], 4); iq.emplace_back(s[0] / 32768.f, s[1] / 32768.f); }
    CHECK(std::fabs((double)iq.size() / 48000 - sec) < 0.1, "WAV length %.1f s", iq.size() / 48000.0);
    return iq;
}
static AutoView hear(std::vector<dect2::cf32> x, double shiftHz, bool async, int mode) {
    std::mt19937 g(2); std::normal_distribution<float> nd(0, 0.02f);
    for (size_t i = 0; i < x.size(); i++) x[i] *= std::polar(1.f, (float)std::fmod(6.283185307179586 * shiftHz * (double)i / 48000, 6.283185307179586));
    for (auto& v : x) v += dect2::cf32(nd(g), nd(g));
    AutoReceiver rx;
    rx.setSilent(true);
    rx.setMode(mode);
    rx.setAsync(async);
    rx.configure(48000);
    for (size_t at = 0; at < x.size(); at += 4096) rx.feed(&x[at], std::min<size_t>(4096, x.size() - at));
    rx.flush();
    const std::vector<dect2::cf32> z(48000);
    rx.feed(z.data(), z.size());
    rx.flush();
    return rx.view();
}

int main() {
    KaalmTxSettings s;
    s.kind = 10; s.kasaCall = "LY1KA-1"; s.kasaSpeed = 1; s.kasaSize = 2; s.kasaPicture = "/tmp/a b.png"; s.kasaValues = "BATT V=3.92\nTEMP C=21.5";
    const KaalmTxSettings t = KaalmTxSettings::parse(s.text());
    CHECK(t.kind == 10 && t.kasaCall == "LY1KA-1" && t.kasaSpeed == 1 && t.kasaSize == 2 && t.kasaPicture == "/tmp/a b.png" && t.kasaValues == s.kasaValues, "settings round trip");
    CHECK(std::strcmp(kasaSize(2).label, "160 x 120") == 0 && kasaSize(9).w8 == 20, "sizes");

    KasaSend d;
    d.callsign = "LY1KA-1";
    d.values = {{"BATT V", 3.92f}, {"TEMP C", 21.5f}};
    d.w8 = 12; d.h8 = 9;
    d.rgb.resize(96 * 72 * 3);
    for (int y = 0; y < 72; y++) for (int x = 0; x < 96; x++) { uint8_t* o = &d.rgb[((size_t)y * 96 + x) * 3]; o[0] = (uint8_t)(x * 2); o[1] = (uint8_t)(y * 3); o[2] = (uint8_t)(((x / 8 + y / 8) & 1) ? 200 : 40); }
    const double pass = kasaPassSeconds(d, 1);
    CHECK(pass > 5 && pass < 200, "pass %.1f s", pass);
    const auto iq = send(1, std::min(60.0, std::ceil(pass * 1.4 + 4)), d);
    for (int a = 0; a < 2; a++) {
        const AutoView v = hear(iq, a ? 3000 : 0, a == 1, 0);
        const auto& k = v.kasa.v;
        CHECK(v.kasa.on && k.callsign == "LY1KA-1", "callsign '%s' (async %d)", k.callsign.c_str(), a);
        bool batt = false, temp = false;
        for (const auto& r : k.tm) { batt = batt || (r.name == "BATT V" && std::fabs(r.value - 3.92f) < 0.02f); temp = temp || (r.name == "TEMP C" && std::fabs(r.value - 21.5f) < 0.02f); }
        CHECK(batt && temp, "named values (async %d), %zu rows", a, k.tm.size());
        CHECK(k.total > 0 && k.have == k.total, "picture %d of %d (async %d)", k.have, k.total, a);
        CHECK(v.kind == AutoKind::Music && v.profileText == "KASA", "shown as KASA");
    }
    // only KAAL-HF is listened for: KASA is not heard
    const AutoView other = hear(iq, 0, false, 7);
    CHECK(!other.kasa.on, "mode KAAL-HF still decoded KASA");
    if (!fails) std::printf("kasa tx: ok\n");
    return fails ? 1 : 0;
}
