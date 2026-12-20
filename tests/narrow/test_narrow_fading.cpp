// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KA-NARROW: every profile through an HF fading channel (fixed seeds, fixed SNR).
#include "narrow_test_channel.h"
#include <cstdio>
using namespace dect2::narrow;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)
static std::vector<uint8_t> bytes(const char* s) { return std::vector<uint8_t>(s, s + std::char_traits<char>::length(s)); }
static std::vector<RxMessage> hear(const std::vector<cf>& x) {
    Receiver rx;
    for (size_t at = 0; at < x.size(); at += 4096) rx.push(&x[at], std::min<size_t>(4096, x.size() - at));
    return rx.take();
}
int main() {
    std::mt19937 g(5);
    {   // HF fading (two taps, 2 ms apart, 1 Hz spread): the slow profiles ride it out with a few dB more
        const struct { Profile p; double snr; } fa[] = {{Profile::Ultra, -8}, {Profile::Balanced, 4}, {Profile::Fast, 14}};
        for (const auto& f : fa) {
            int ok = 0;
            for (int k = 0; k < 4; k++) {
                const auto sig = nt::watterson(modulate(f.p, bytes("CQ CQ de LY1KA KAMS test")), 2.0, 1.0, g);
                const auto m = hear(nt::channel(sig, 12000, 12000, 10, f.snr, g));
                ok += m.size() == 1 && m[0].data == bytes("CQ CQ de LY1KA KAMS test");
            }
            CHECK(ok >= 3, "%s fading: %d of 4", params(f.p).name, ok);
            std::printf("%s fading at %.0f dB: %d of 4\n", params(f.p).name, f.snr, ok);
        }
    }
    if (fails) { std::printf("%d FAILED\n", fails); return 1; }
    std::printf("all good\n");
    return 0;
}
