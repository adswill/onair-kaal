// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KAPS transmit through the app: the settings survive a save, Start refuses a missing callsign, and KaalmTxController writes a WAV of beacons
// that kaps::Bank reads back (the first at once, the next after the interval), both profiles, on a moved channel.
#include "kaalm_tx.h"
#include "kaalm_tx_settings.h"
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>
using namespace kaalapp;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)

static std::vector<dect2::cf32> send(int profile, int channel, int interval, double sec) {
    const std::filesystem::path p = std::filesystem::temp_directory_path() / ("kaps_app_" + std::to_string((long)std::chrono::steady_clock::now().time_since_epoch().count()) + ".wav");
    KaalmTxController tx;
    KaalmTxConfig c;
    c.kind = TxKind::Kaps; c.toWav = true; c.wavPath = p.string(); c.seconds = sec;
    c.kapsProfile = profile; c.kapsChannel = channel; c.kapsIntervalSec = interval;
    std::string err;
    CHECK(!tx.start(c, err) && !err.empty(), "started without a callsign");
    c.kapsBeacon.call = "LT1ABC"; c.kapsBeacon.lat = 54.6872; c.kapsBeacon.lon = 25.2797; c.kapsBeacon.icon = 7; c.kapsBeacon.status = "on air";
    CHECK(tx.start(c, err), "start: %s", err.c_str());
    for (int i = 0; i < 3000 && tx.running(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    tx.stop();
    std::ifstream f(p, std::ios::binary);
    const std::vector<char> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    f.close();
    std::error_code ec; std::filesystem::remove(p, ec);
    std::vector<dect2::cf32> iq;
    for (size_t at = 44; at + 4 <= b.size(); at += 4) { int16_t s[2]; std::memcpy(s, &b[at], 4); iq.emplace_back(s[0] / 32768.f, s[1] / 32768.f); }
    return iq;
}

int main() {
    KaalmTxSettings s;
    s.kind = 9; s.kapsCall = "LT1ABC"; s.kapsLat = -33.86; s.kapsLon = 151.21; s.kapsIcon = 9; s.kapsProfile = 0; s.kapsChannel = -3; s.kapsInterval = 120;
    s.kapsMotion = true; s.kapsAlt = 1200; s.kapsSpeed = 90; s.kapsHeading = 270; s.kapsTelemetry = true; s.kapsBattery = 55; s.kapsTemp = -4.5; s.kapsUser[2] = 200; s.kapsStatus = "hiking";
    const KaalmTxSettings t = KaalmTxSettings::parse(s.text());
    CHECK(t.kind == 9 && t.kapsCall == "LT1ABC" && std::fabs(t.kapsLat + 33.86) < 1e-6 && std::fabs(t.kapsLon - 151.21) < 1e-6 && t.kapsIcon == 9 && t.kapsProfile == 0
          && t.kapsChannel == -3 && t.kapsInterval == 120 && t.kapsMotion && t.kapsAlt == 1200 && t.kapsSpeed == 90 && t.kapsHeading == 270 && t.kapsTelemetry
          && t.kapsBattery == 55 && std::fabs(t.kapsTemp + 4.5) < 1e-6 && t.kapsUser[2] == 200 && t.kapsStatus == "hiking", "settings");

    for (int profile = 0; profile < 2; profile++) {
        const int channel = profile ? 2 : -3;
        const std::vector<dect2::cf32> x = send(profile, channel, profile ? 8 : 40, profile ? 14 : 45);
        dect2::kaps::Bank bank;
        for (size_t at = 0; at < x.size(); at += 4096) bank.push(&x[at], std::min<size_t>(4096, x.size() - at));
        const std::vector<dect2::cf32> z(96000);
        bank.push(z.data(), z.size());
        const auto got = bank.take(true);
        std::printf("profile %d channel %d: %zu beacons in %.0f s\n", profile, channel, got.size(), x.size() / 48000.0);
        int onChannel = 0;
        for (const auto& h : got) onChannel += h.channel == channel;   // a strong beacon is also heard a little on the channels beside it
        CHECK(onChannel >= (profile ? 2 : 1), "beacons heard on the channel: %d of %zu", onChannel, got.size());
        for (const auto& h : got)
            CHECK(h.beacon.call == "LT1ABC" && std::fabs(h.beacon.lat - 54.6872) < 1e-3 && std::fabs(h.beacon.lon - 25.2797) < 1e-3 && h.beacon.icon == 7 && h.beacon.status == "on air", "beacon '%s'", h.beacon.call.c_str());
    }
    std::printf(fails ? "FAILED\n" : "ok\n");
    return fails ? 1 : 0;
}
