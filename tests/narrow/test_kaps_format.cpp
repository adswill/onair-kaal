// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KAPS beacon format: every field survives pack / unpack within the rounding the format says; the position and callsign part is 100 bits; bad input is refused.
#include "dect2/narrow/kaps.h"
#include <cmath>
#include <cstdio>
using namespace dect2::kaps;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)
int main() {
    Beacon b;
    b.call = "LY1KA-12"; b.lat = 54.687157; b.lon = 25.279652; b.icon = 17;
    CHECK(packedBits(b) == 100, "position + callsign is %d bits", packedBits(b));
    auto p = pack(b);
    CHECK(p.size() == 13, "13 bytes, got %zu", p.size());
    Beacon o;
    CHECK(unpack(p, o), "unpack");
    CHECK(o.call == b.call && o.icon == 17 && !o.hasMotion && !o.hasTelemetry && o.status.empty(), "plain fields");
    CHECK(std::fabs(o.lat - b.lat) < 3e-5 && std::fabs(o.lon - b.lon) < 3e-5, "position %.6f %.6f", o.lat, o.lon);
    CHECK(distanceKm(b.lat, b.lon, o.lat, o.lon) < 0.005, "within 5 m");
    // everything, at the corners of the ranges
    Beacon f;
    f.call = "9A/DL1ABC"; f.call.resize(8);   // 8 characters
    f.lat = -89.99; f.lon = -179.99; f.icon = 63;
    f.hasMotion = true; f.altM = 65000; f.speedKmh = 511; f.headingDeg = 359;
    f.hasTelemetry = true; f.batteryPct = 100; f.tempC = -60; f.user[0] = 0; f.user[1] = 255; f.user[2] = 128;
    f.status = "Balloon on the way up, all good. 73 de the whole crew of the launch";   // 67: cut to 60
    p = pack(f);
    CHECK(unpack(p, o), "unpack full");
    CHECK(o.call == f.call && o.icon == 63 && o.hasMotion && o.hasTelemetry, "full fields");
    CHECK(std::fabs(o.altM - 65000) <= 8 && o.speedKmh == 511 && o.headingDeg == 359, "motion");
    CHECK(o.batteryPct == 100 && o.tempC == -60 && o.user[0] == 0 && o.user[1] == 255 && o.user[2] == 128, "telemetry");
    CHECK(o.status == f.status.substr(0, 60) && o.status.size() == 60, "status '%s'", o.status.c_str());
    CHECK(p.size() * 8 < 100 + 31 + 39 + 6 + 420 + 8, "size %zu", p.size());
    // the middle of the ranges, signed values
    Beacon m;
    m.call = "N0CALL"; m.lat = -33.8688; m.lon = 151.2093; m.hasMotion = true; m.altM = -12; m.speedKmh = 87; m.headingDeg = 271;
    m.hasTelemetry = true; m.batteryPct = 42; m.tempC = -7.5; m.status = "ok";
    CHECK(unpack(pack(m), o), "unpack mid");
    CHECK(std::fabs(o.lat - m.lat) < 3e-5 && std::fabs(o.lon - m.lon) < 3e-5 && std::fabs(o.altM - m.altM) <= 4 && o.speedKmh == 87 && o.headingDeg == 271 && o.tempC == -7.5 && o.batteryPct == 42 && o.status == "ok", "mid values");
    // longitude wraps, a lower case callsign and a bad one
    Beacon w; w.call = "AB1"; w.lon = 190;
    CHECK(unpack(pack(w), o) && std::fabs(o.lon - (-170)) < 1e-4, "lon wrap %.5f", o.lon);
    CHECK(pack(Beacon{"ab1"}).empty() && pack(Beacon{""}).empty() && pack(Beacon{"TOOLONG123"}).empty() && pack(Beacon{"A B"}).empty(), "bad callsigns");
    // damaged input
    CHECK(!unpack({}, o) && !unpack({0x20}, o), "short");
    auto q = pack(m); q.resize(q.size() - 3);
    CHECK(!unpack(q, o), "cut off");
    q = pack(m); q[0] = (uint8_t)((q[0] & 0x1f) | 0xc0);   // version 6
    CHECK(!unpack(q, o), "version");
    CHECK(std::fabs(distanceKm(0, 0, 0, 1) - 111.19) < 0.1 && std::fabs(bearingDeg(0, 0, 1, 0)) < 0.01 && std::fabs(bearingDeg(0, 0, 0, 1) - 90) < 0.01, "geometry");
    if (fails) { std::printf("%d FAILED\n", fails); return 1; }
    std::printf("all good\n");
    return 0;
}
