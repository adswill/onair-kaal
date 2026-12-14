// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The new KAVA sound is the same on every computer: the same music gives the same packets and the same packets the same sound, bit for bit, on
// macOS, Linux and Windows. The numbers below were made on macOS arm64.
#include "kava.h"
#include <cstdint>
#include <cstdio>
#include <vector>

static uint64_t fnv(const void* p, size_t n, uint64_t h) {
    const unsigned char* b = (const unsigned char*)p;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 1099511628211ull;
    return h;
}
int main() {
    // whole numbers only, so that the music itself does not depend on the computer: three triangle waves, a beat and a little noise
    const size_t frames = 5 * KAVA_MUSIC4_PACKET_FRAMES;
    std::vector<float> pcm(2 * frames);
    uint32_t r = 1;
    const auto tri = [](size_t i, int period) { const int x = (int)(i % (size_t)period); return (x < period / 2 ? x : period - x) * 16384 / period - 4096; };
    for (size_t i = 0; i < frames; i++) {
        r = r * 1664525u + 1013904223u;
        const int noise = (int)(r >> 21) - 1024, beat = i % 24000 < 6000 ? noise * 4 : noise / 8;
        pcm[2 * i] = (float)(tri(i, 220) + tri(i, 146) / 2 + beat) / 32768.f;
        pcm[2 * i + 1] = (float)(tri(i, 220) / 2 + tri(i, 92) + beat) / 32768.f;
    }
    struct Want { int kbit; uint64_t packets, sound; };
    const Want want[] = {
        {4, 0xe0a831db1729665full, 0x91a9e24498f0520aull},
        {8, 0x842d0692f9be1640ull, 0x6a53371e1aad17c0ull},
        {16, 0xfac0f580a41b2506ull, 0x0a06bb89550743c7ull},
        {32, 0x3b1bc390bd209634ull, 0xeb55372a41ce91e3ull},
    };
    int bad = 0;
    for (const Want& w : want) {
        kava_music4_encoder* e = kava_music4_encoder_create(w.kbit);
        kava_music4_decoder* d = kava_music4_decoder_create(w.kbit);
        if (!e || !d || kava_music4_encoder_push(e, pcm.data(), frames) < 0 || kava_music4_encoder_finish(e) < 0) { printf("FAIL %d kbit/s: cannot encode\n", w.kbit); return 1; }
        uint64_t hp = 1469598103934665603ull, hs = hp;
        std::vector<uint8_t> pk(KAVA_MUSIC4_MAX_PACKET_BYTES);
        std::vector<float> out(2 * KAVA_MUSIC4_PACKET_FRAMES);
        size_t len = 0, packets = 0, heard = 0;
        const auto drain = [&] { for (size_t n; (n = kava_music4_decoder_read(d, out.data(), KAVA_MUSIC4_PACKET_FRAMES)) > 0; heard += n) hs = fnv(out.data(), n * 2 * sizeof(float), hs); };
        while (kava_music4_encoder_pull(e, pk.data(), pk.size(), &len) == 1) {
            packets++;
            hp = fnv(pk.data(), len, hp);
            if (kava_music4_decode(d, pk.data(), len) < 0) bad++;
            drain();
        }
        if (kava_music4_decoder_finish(d) < 0) bad++;
        drain();
        kava_music4_encoder_destroy(e);
        kava_music4_decoder_destroy(d);
        const bool ok = hp == w.packets && hs == w.sound && packets >= 5 && heard == packets * KAVA_MUSIC4_PACKET_FRAMES;
        printf("%s {%d, 0x%016llxull, 0x%016llxull}, %zu packets, %zu frames\n", ok ? "ok  " : "FAIL", w.kbit, (unsigned long long)hp, (unsigned long long)hs, packets, heard);
        bad += !ok;
    }
    return bad ? 1 : 0;
}
