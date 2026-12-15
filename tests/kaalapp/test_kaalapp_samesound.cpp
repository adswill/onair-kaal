// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The new KAVA sound is the same on every computer: the same packets give the same sound, bit for bit, on macOS, Linux and Windows. From 16 kbit/s the
// same music also gives the same packets. At 4 and 8 kbit/s the packets depend a little on the computer that makes them (each is a valid choice), so
// there every computer must play the stored ones of samesound_packets.h, made with KAAL 2.0. From 16 kbit/s the numbers are those of KAAL 2.1, whose
// encoder picks another, equally good packet here and there; 2.0 and 2.1 play each other's packets alike.
#include "kava.h"
#include "samesound_packets.h"
#include <cstdint>
#include <cstdio>
#include <cstring>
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
    struct Want { int kbit; uint64_t packets, sound; const unsigned char* stored; size_t storedBytes; };
    const Want want[] = {
        {4, 0x9c47e8ffc87452e0ull, 0xea7377c623bbcef0ull, kPackets4, sizeof kPackets4},
        {8, 0x173e3b32c1212837ull, 0x347fe81b4b64f027ull, kPackets8, sizeof kPackets8},
        {16, 0xc6fb07e816ed9fadull, 0x23d0abc490eced22ull, nullptr, 0},
        {32, 0xe9a613ddc83607cfull, 0x54ace5dd2ff071cfull, nullptr, 0},
        {72, 0x244c53f46437cf00ull, 0x512e1fbc11a1b792ull, nullptr, 0},
        {128, 0xbda15da8af2c58edull, 0xa6021bb03770f898ull, nullptr, 0},
    };
    int bad = 0;
    for (const Want& w : want) {
        kava_music4_encoder* e = kava_music4_encoder_create(w.kbit);
        kava_music4_decoder* d = kava_music4_decoder_create(w.kbit);
        if (!e || !d || kava_music4_encoder_push(e, pcm.data(), frames) < 0 || kava_music4_encoder_finish(e) < 0) { printf("FAIL %d kbit/s: cannot encode\n", w.kbit); return 1; }
        uint64_t hp = 1469598103934665603ull, hs = hp;
        std::vector<uint8_t> pk(KAVA_MUSIC4_MAX_PACKET_BYTES);
        std::vector<float> out(2 * KAVA_MUSIC4_PACKET_FRAMES);
        size_t len = 0, packets = 0, heard = 0, bytes = 0;
        const auto drain = [&] { for (size_t n; (n = kava_music4_decoder_read(d, out.data(), KAVA_MUSIC4_PACKET_FRAMES)) > 0; heard += n) hs = fnv(out.data(), n * 2 * sizeof(float), hs); };
        while (kava_music4_encoder_pull(e, pk.data(), pk.size(), &len) == 1) {
            if (w.stored) {   // the encoder must work here too and give as many packets of the same length; the stored ones are played
                if (bytes + len > w.storedBytes) { bad++; break; }
                std::memcpy(pk.data(), w.stored + bytes, len);
            }
            packets++;
            bytes += len;
            hp = fnv(pk.data(), len, hp);
            if (kava_music4_decode(d, pk.data(), len) < 0) bad++;
            drain();
        }
        if (kava_music4_decoder_finish(d) < 0) bad++;
        drain();
        kava_music4_encoder_destroy(e);
        kava_music4_decoder_destroy(d);
        const bool ok = hp == w.packets && hs == w.sound && packets >= 5 && heard == packets * KAVA_MUSIC4_PACKET_FRAMES && (!w.stored || bytes == w.storedBytes);
        printf("%s {%d, 0x%016llxull, 0x%016llxull}, %zu packets, %zu frames\n", ok ? "ok  " : "FAIL", w.kbit, (unsigned long long)hp, (unsigned long long)hs, packets, heard);
        bad += !ok;
    }
    return bad ? 1 : 0;
}
