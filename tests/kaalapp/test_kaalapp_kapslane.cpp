// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KAPS in the app's receiver: three stations on three channels (one walking, so it gets a track) go into AutoReceiver in mode 8 at 48 kHz and at 250 kHz, with
// and without its own thread; the list has the callsigns with position, motion, telemetry and status. Automatic mode does not look for KAPS.
#include "auto_rx.h"
#include <cmath>
#include <cstdio>
#include <random>
using namespace kaalapp;
namespace kp = dect2::kaps;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)

static std::vector<dect2::cf32> signal48() {
    std::vector<dect2::cf32> x(48000 * 9);
    auto put = [&](const kp::Beacon& b, dect2::narrow::Profile p, int ch, double at) {
        const auto s = kp::modulate(p, b, ch);
        for (size_t i = 0; i < s.size() && (size_t)(at * 48000) + i < x.size(); i++) x[(size_t)(at * 48000) + i] += 0.25f * s[i];
    };
    kp::Beacon a; a.call = "LY1KA-9"; a.lat = 54.6872; a.lon = 25.2797; a.icon = 9; a.hasMotion = true; a.altM = 112; a.speedKmh = 18; a.headingDeg = 38; a.status = "walking";
    kp::Beacon c; c.call = "DL1ABC"; c.lat = 52.52; c.lon = 13.405; c.hasTelemetry = true; c.batteryPct = 80; c.tempC = 21.5; c.status = "home";
    put(a, dect2::narrow::Profile::Balanced, -2, 0.5);
    a.lat += 0.002; a.lon += 0.003;
    put(a, dect2::narrow::Profile::Balanced, -2, 5.0);   // it moved: the track gets a second point
    put(c, dect2::narrow::Profile::Balanced, 2, 1.0);
    std::mt19937 g(5); std::normal_distribution<float> nd(0.f, 0.004f);
    for (auto& v : x) v += dect2::cf32(nd(g), nd(g));
    return x;
}
static std::vector<dect2::cf32> upsample(const std::vector<dect2::cf32>& x, int k) {   // k times the rate, linear: the signal stays in the middle 48 kHz
    std::vector<dect2::cf32> y(x.size() * (size_t)k);
    for (size_t i = 0; i < y.size(); i++) { const size_t j = i / (size_t)k; const float u = (float)(i % (size_t)k) / (float)k; y[i] = x[j] * (1 - u) + x[std::min(j + 1, x.size() - 1)] * u; }
    return y;
}
static AutoView hear(const std::vector<dect2::cf32>& x, double rate, int mode, bool async) {
    AutoReceiver rx;
    rx.setSilent(true);
    rx.setMode(mode);
    rx.setAsync(async);
    rx.configure(rate);
    for (size_t at = 0; at < x.size(); at += 4096) rx.feed(&x[at], std::min<size_t>(4096, x.size() - at));
    const std::vector<dect2::cf32> z((size_t)rate);
    rx.feed(z.data(), z.size());
    rx.flush();
    rx.feed(z.data(), (size_t)(rate * 0.3));   // the view is made at most 5 times a second of signal: this much of silence shows what the queue finished
    return rx.view();
}
static void checkList(const AutoView& v, const char* what) {
    CHECK(v.kaps.count() == 2, "%s: %zu stations", what, v.kaps.count());
    if (v.kaps.count() != 2) return;
    for (const KapsRow& r : *v.kaps.rows) {
        const auto& b = r.st.beacon;
        if (b.call == "LY1KA-9") CHECK(b.hasMotion && b.speedKmh == 18 && b.status == "walking" && std::fabs(b.lat - 54.6892) < 1e-3 && r.track.size() == 2 && r.moving() && r.st.count == 2, "%s: walker (%zu points, %d beacons)", what, r.track.size(), r.st.count);
        else if (b.call == "DL1ABC") CHECK(b.hasTelemetry && b.batteryPct == 80 && b.status == "home" && r.track.size() == 1 && !r.moving() && r.st.count == 1, "%s: home station", what);
        else CHECK(false, "%s: unexpected %s", what, b.call.c_str());
    }
}
int main() {
    const std::vector<dect2::cf32> x = signal48(), y = upsample(x, 5);
    checkList(hear(x, 48000, 8, false), "48 kHz");
    checkList(hear(y, 240000, 8, true), "240 kHz");
    const std::vector<dect2::cf32> head(x.begin(), x.begin() + 48000 * 3);   // the first beacon is whole by then
    CHECK(hear(head, 48000, 0, false).kaps.count() == 0, "automatic mode listened for KAPS");
    CHECK(hear(head, 48000, 7, false).kaps.count() == 0, "another mode listened for KAPS");
    std::printf(fails ? "FAILED\n" : "ok\n");
    return fails ? 1 : 0;
}
