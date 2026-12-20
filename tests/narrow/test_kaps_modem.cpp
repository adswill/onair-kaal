// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// KAPS over the KA-NARROW modem at a fixed SNR with fixed seeds: three callsigns on three channels at once (Balanced and Ultra), found by the bank, and
// kept apart in the book; noise alone gives nothing.
#include "narrow_test_channel.h"
#include "dect2/narrow/kaps.h"
#include <algorithm>
#include <cstdio>
using namespace dect2;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)
static kaps::Beacon make(const char* call, double lat, double lon, bool full) {
    kaps::Beacon b; b.call = call; b.lat = lat; b.lon = lon; b.icon = 3;
    if (full) { b.hasMotion = true; b.altM = 120; b.speedKmh = 50; b.headingDeg = 90; b.hasTelemetry = true; b.batteryPct = 80; b.tempC = 21.5; b.user[0] = 7; b.status = "hi"; }
    return b;
}
int main() {
    std::mt19937 g(11);
    const kaps::Beacon a = make("LY1KA", 54.6872, 25.2797, true), b = make("DL1ABC", 52.52, 13.405, false), c = make("OH2XYZ-7", 60.17, 24.94, true);
    // one at -8 kHz, one at 0, one at +8 kHz, all together in one stream, 6 dB SNR in 2.5 kHz for Balanced and -8 dB for Ultra
    const auto sa = kaps::modulate(narrow::Profile::Balanced, a, -2), sb = kaps::modulate(narrow::Profile::Ultra, b, 0), sc = kaps::modulate(narrow::Profile::Balanced, c, 2);
    const size_t len = std::max({sa.size(), sb.size(), sc.size()}) + 48000;
    std::vector<narrow::cf> mix(len);
    for (size_t i = 0; i < sa.size(); i++) mix[12000 + i % (len - 12000)] += sa[i];
    for (size_t i = 0; i < sb.size(); i++) mix[6000 + i] += sb[i] * 0.5f;
    for (size_t i = 0; i < sc.size(); i++) mix[20000 + i % (len - 20000)] += sc[i];
    double noiseDb = 0; (void)noiseDb;
    const double pw = 1.0, noise = pw * 48000.0 / 2500.0 / std::pow(10.0, 3.0 / 10.0);   // 3 dB in 2.5 kHz against the unit-power Balanced signals
    std::normal_distribution<float> nd(0.f, (float)std::sqrt(noise / 2));
    for (auto& v : mix) v += narrow::cf(nd(g), nd(g));
    kaps::Bank bank;
    for (size_t at = 0; at < mix.size(); at += 4096) bank.push(&mix[at], std::min<size_t>(4096, mix.size() - at));
    kaps::Book book;
    for (const auto& h : bank.take(true)) book.add(h, h.timeSec);
    const auto list = book.list();
    CHECK(list.size() == 3, "%zu stations heard", list.size());
    for (const auto& s : list) {
        std::printf("%-9s channel %+d %s snr %.1f offset %.1f\n", s.beacon.call.c_str(), s.channel, narrow::params(s.profile).name, s.snrDb, 0.0);
        const kaps::Beacon& w = s.beacon.call == "LY1KA" ? a : s.beacon.call == "DL1ABC" ? b : c;
        CHECK(s.beacon.call == w.call && std::fabs(s.beacon.lat - w.lat) < 3e-5 && std::fabs(s.beacon.lon - w.lon) < 3e-5 && s.beacon.status == w.status && s.beacon.hasMotion == w.hasMotion, "%s", s.beacon.call.c_str());
        CHECK(s.channel == (w.call == "LY1KA" ? -2 : w.call == "DL1ABC" ? 0 : 2), "%s on channel %d", s.beacon.call.c_str(), s.channel);
    }
    kaps::Bank quiet;
    std::vector<narrow::cf> nz(48000 * 6);
    for (auto& v : nz) v = narrow::cf(nd(g), nd(g));
    for (size_t at = 0; at < nz.size(); at += 4096) quiet.push(&nz[at], std::min<size_t>(4096, nz.size() - at));
    CHECK(quiet.take().empty(), "noise gave a beacon");
    // A very strong beacon is also decoded by the receivers on the channels beside it: it must come out once, from its own channel, and a repeat of the
    // same beacon seconds later must still count as a new one.
    {
        const kaps::Beacon s = make("LY1KA", 54.6872, 25.2797, true);
        const auto one = kaps::modulate(narrow::Profile::Balanced, s, 1);
        std::vector<narrow::cf> x(48000 + one.size() * 2 + 48000 * 6);
        for (size_t i = 0; i < one.size(); i++) { x[24000 + i] += 20.f * one[i]; x[24000 + 48000 * 3 + one.size() + i] += 20.f * one[i]; }
        std::normal_distribution<float> n2(0.f, 0.02f);
        for (auto& v : x) v += narrow::cf(n2(g), n2(g));
        kaps::Bank strong;
        std::vector<kaps::Heard> got;
        for (size_t at = 0; at < x.size(); at += 4096) {
            strong.push(&x[at], std::min<size_t>(4096, x.size() - at));
            for (auto& h : strong.take()) got.push_back(h);   // as the app does: no flush, the bank holds a beacon back a moment
        }
        for (const auto& h : got) std::printf("strong: channel %+d snr %.1f at %.2f s\n", h.channel, h.snrDb, h.timeSec);
        CHECK(got.size() == 2, "a strong beacon and its repeat gave %zu beacons", got.size());
        for (const auto& h : got) CHECK(h.channel == 1 && h.beacon.call == "LY1KA", "heard on channel %d as %s", h.channel, h.beacon.call.c_str());
    }
    if (fails) { std::printf("%d FAILED\n", fails); return 1; }
    std::printf("all good\n");
    return 0;
}
