// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KA-NARROW demo for SDR++ (or any IQ player): the three KAMS speeds side by side in one 48 kHz stereo 16-bit IQ wav.
//   -12 kHz  Fast     (2.5 kHz wide, repeats every 4 s)
//     0 kHz  Balanced (450 Hz wide, repeats every 8 s)
//   +12 kHz  Ultra    (75 Hz wide, one long burst)
// Every one sends "CQ CQ de LY1KA KAMS test". Then it decodes its own file back, one band at a time, and says so.
// Usage: kams_demo out.wav
#include "dect2/narrow/narrow.h"
#include "dect2/narrow/textpack.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
using namespace dect2::narrow;
static const char* kText = "CQ CQ de LY1KA KAMS test";
static void put32(FILE* f, uint32_t v) { for (int i = 0; i < 4; i++) fputc((int)((v >> (8 * i)) & 255), f); }
static void put16(FILE* f, uint16_t v) { fputc(v & 255, f); fputc(v >> 8, f); }
int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "usage: kams_demo out.wav\n"); return 2; }
    const std::vector<uint8_t> msg = packText(kText);   // the KAMS text path: packed before it is sent
    const size_t total = 48000 * 40;
    std::vector<cf> mix(total);
    struct Band { Profile p; double off; double every; } bands[] = {{Profile::Fast, -12000, 4}, {Profile::Balanced, 0, 8}, {Profile::Ultra, 12000, 40}};
    for (const Band& b : bands) {
        const auto s = modulate(b.p, msg);
        for (double at = 1.0; at * 48000 + s.size() < total; at += b.every) {
            const size_t a0 = (size_t)(at * 48000);
            for (size_t i = 0; i < s.size(); i++) {
                const double ph = 2 * 3.14159265358979 * b.off * (double)(a0 + i) / 48000.0;
                mix[a0 + i] += 0.25f * s[i] * cf((float)std::cos(ph), (float)std::sin(ph));
            }
        }
    }
    std::mt19937 g(7);
    std::normal_distribution<float> nd(0.f, 0.004f);
    for (auto& v : mix) v += cf(nd(g), nd(g));
    FILE* f = std::fopen(argv[1], "wb");
    if (!f) { std::perror("open"); return 1; }
    const uint32_t bytes = (uint32_t)(total * 4);
    std::fwrite("RIFF", 1, 4, f); put32(f, 36 + bytes); std::fwrite("WAVEfmt ", 1, 8, f);
    put32(f, 16); put16(f, 1); put16(f, 2); put32(f, 48000); put32(f, 48000 * 4); put16(f, 4); put16(f, 16);
    std::fwrite("data", 1, 4, f); put32(f, bytes);
    for (const auto& v : mix) {
        put16(f, (uint16_t)(int16_t)std::lrint(std::max(-1.f, std::min(1.f, v.real())) * 32767));
        put16(f, (uint16_t)(int16_t)std::lrint(std::max(-1.f, std::min(1.f, v.imag())) * 32767));
    }
    std::fclose(f);
    // read it back through the receiver, one band at a time
    int bad = 0;
    for (const Band& b : bands) {
        Receiver rx;
        std::vector<cf> blk(4096);
        for (size_t at = 0; at < total; at += 4096) {
            const size_t n = std::min<size_t>(4096, total - at);
            for (size_t i = 0; i < n; i++) {
                const double ph = -2 * 3.14159265358979 * b.off * (double)(at + i) / 48000.0;
                const cf q(std::lrint(mix[at + i].real() * 32767) / 32767.f, std::lrint(mix[at + i].imag() * 32767) / 32767.f);
                blk[i] = q * cf((float)std::cos(ph), (float)std::sin(ph));
            }
            rx.push(blk.data(), n);
        }
        const auto m = rx.take();
        int ok = 0;
        for (const auto& r : m) ok += r.data == msg && r.profile == b.p;
        std::printf("%-10s %2zu decoded, %d correct\n", params(b.p).name, m.size(), ok);
        if (!ok) bad++;
    }
    std::printf("wrote %s (%.0f s)\n", argv[1], total / 48000.0);
    return bad ? 1 : 0;
}
