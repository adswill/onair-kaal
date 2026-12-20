// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KAPS demo for SDR++ (or any IQ player): three stations at once in one 48 kHz stereo 16-bit IQ wav (set the radio's mode to IQ, centre 0).
//   -8 kHz  LY1KA-9   Balanced  every 12 s, walking along a road
//    0 kHz  OH2XYZ    Ultra     every 60 s, a balloon with telemetry
//   +8 kHz  DL1ABC    Balanced  every 15 s, fixed
// Then it decodes its own file back through the receiver bank and says what it heard. Usage: kaps_demo out.wav
#include "dect2/narrow/kaps.h"
#include <cmath>
#include <cstdio>
#include <random>
using namespace dect2;
static void put32(FILE* f, uint32_t v) { for (int i = 0; i < 4; i++) fputc((int)((v >> (8 * i)) & 255), f); }
static void put16(FILE* f, uint16_t v) { fputc(v & 255, f); fputc(v >> 8, f); }
int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "usage: kaps_demo out.wav\n"); return 2; }
    const size_t total = 48000 * 125;
    std::vector<narrow::cf> mix(total);
    struct St { const char* call; narrow::Profile p; int ch; double every; int icon; } st[] = {
        {"LY1KA-9", narrow::Profile::Balanced, -2, 12, 9}, {"OH2XYZ", narrow::Profile::Ultra, 0, 60, 21}, {"DL1ABC", narrow::Profile::Balanced, 2, 15, 1}};
    int sent = 0;
    for (const St& s : st) {
        int n = 0;
        for (double at = 1.0 + 2.3 * (&s - st); at < 110; at += s.every, n++) {
            kaps::Beacon b; b.call = s.call; b.icon = s.icon;
            if (s.ch == -2) { b.lat = 54.6872 + 0.0009 * n; b.lon = 25.2797 + 0.0012 * n; b.hasMotion = true; b.altM = 112; b.speedKmh = 18; b.headingDeg = 38; b.status = "walking to the hill"; }
            else if (s.ch == 0) { b.lat = 60.17 + 0.02 * n; b.lon = 24.94 - 0.03 * n; b.hasMotion = true; b.altM = 800 + 650 * n; b.speedKmh = 24; b.headingDeg = 285; b.hasTelemetry = true; b.batteryPct = 91 - 4 * n; b.tempC = 14 - 9.5 * n; b.user[0] = 40 + n; b.status = "balloon going up"; }
            else { b.lat = 52.52; b.lon = 13.405; b.status = "home station"; }
            const auto sig = kaps::modulate(s.p, b, s.ch);
            const size_t a0 = (size_t)(at * 48000);
            if (a0 + sig.size() >= total) continue;
            for (size_t i = 0; i < sig.size(); i++) mix[a0 + i] += 0.25f * sig[i];
            sent++;
        }
    }
    std::mt19937 g(7);
    std::normal_distribution<float> nd(0.f, 0.004f);
    for (auto& v : mix) v += narrow::cf(nd(g), nd(g));
    FILE* f = std::fopen(argv[1], "wb");
    if (!f) { std::perror("open"); return 1; }
    const uint32_t bytes = (uint32_t)(total * 4);
    std::fwrite("RIFF", 1, 4, f); put32(f, 36 + bytes); std::fwrite("WAVEfmt ", 1, 8, f);
    put32(f, 16); put16(f, 1); put16(f, 2); put32(f, 48000); put32(f, 48000 * 4); put16(f, 4); put16(f, 16);
    std::fwrite("data", 1, 4, f); put32(f, bytes);
    std::vector<narrow::cf> q(total);
    for (size_t i = 0; i < total; i++) {
        const int16_t re = (int16_t)std::lrint(std::max(-1.f, std::min(1.f, mix[i].real())) * 32767), im = (int16_t)std::lrint(std::max(-1.f, std::min(1.f, mix[i].imag())) * 32767);
        put16(f, (uint16_t)re); put16(f, (uint16_t)im);
        q[i] = narrow::cf(re / 32767.f, im / 32767.f);
    }
    std::fclose(f);
    kaps::Bank bank;
    for (size_t at = 0; at < total; at += 4096) bank.push(&q[at], std::min<size_t>(4096, total - at));
    const auto heard = bank.take(true);
    for (const auto& h : heard) std::printf("%6.1f s  %-8s channel %+d  %-8s %.4f %.4f  %s\n", h.timeSec, h.beacon.call.c_str(), h.channel, narrow::params(h.profile).name, h.beacon.lat, h.beacon.lon, h.beacon.status.c_str());
    std::printf("wrote %s (%.0f s), %d beacons sent, %zu heard\n", argv[1], total / 48000.0, sent, heard.size());
    return heard.size() == (size_t)sent ? 0 : 1;
}
