// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KA-NARROW: every profile sends a message through AWGN with a carrier offset and is found without being told which profile it is; noise alone
// gives nothing; the pulse has unit energy. Fixed seeds, fixed SNR.
#include "narrow_test_channel.h"
#include "dect2/narrow/textpack.h"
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
    double e = 0; for (int i = -400; i <= 400; i++) e += std::pow(rrc(i / 100.0, 0.35), 2) / 100.0;
    CHECK(std::fabs(e - 1) < 0.02, "pulse energy %.3f", e);
    struct C { Profile p; double snr, off; const char* msg; } cases[] = {
        {Profile::Fast, 8, 123, "CQ CQ de LY1KA KAMS test"},
        {Profile::Balanced, 0, -61, "CQ CQ de LY1KA KAMS test"},
        {Profile::Ultra, -12, 17, "CQ CQ de LY1KA KAMS test"},
    };
    std::mt19937 g(5);
    {   // loopback without a channel, then with the carrier offset only: every profile
        for (int pi = 0; pi < kProfiles; pi++) {
            const Profile p = (Profile)pi;
            const auto sig = modulate(p, bytes("CQ CQ de LY1KA KAMS test"));
            for (double off : {0.0, 0.8 * params(p).searchHz}) {
                std::vector<cf> y(12000 + sig.size() + 12000);
                for (size_t i = 0; i < sig.size(); i++) { const double ph = 2 * 3.14159265358979 * off * (double)(12000 + i) / 48000.0; y[12000 + i] = sig[i] * cf((float)std::cos(ph), (float)std::sin(ph)); }
                const auto m = hear(y);
                CHECK(m.size() == 1 && m[0].data == bytes("CQ CQ de LY1KA KAMS test") && m[0].profile == p && std::fabs(m[0].offsetHz - off) < 1.0, "%s loopback offset %.1f: %zu messages", params(p).name, off, m.size());
            }
        }
    }
    for (const C& c : cases) {
        const auto sig = modulate(c.p, bytes(c.msg));
        const auto m = hear(nt::channel(sig, 24000, 24000, c.off, c.snr, g));
        CHECK(m.size() == 1 && m[0].data == bytes(c.msg) && m[0].profile == c.p, "%s: %zu messages", params(c.p).name, m.size());
        if (m.size() == 1) std::printf("%s: snr %.1f (set %.1f), offset %.2f (set %.1f)\n", params(c.p).name, m[0].snrDb, c.snr, m[0].offsetHz, c.off);
    }
    {   // short frames: a packed 13-character call is a short burst (it was 24 s as a full frame) and still comes back, with a carrier offset
        const std::vector<uint8_t> d = packText("CQ DE LY2ZZ K");
        CHECK(d.size() <= 6 && isShortClass(Profile::Ultra, classFor(Profile::Ultra, d)), "packed call is %zu bytes", d.size());
        CHECK(burstSeconds(Profile::Ultra, d) < 8.0, "short burst takes %.1f s", burstSeconds(Profile::Ultra, d));
        const auto m = hear(nt::channel(modulate(Profile::Ultra, d), 12000, 12000, -23, -12, g));
        std::string back;
        CHECK(m.size() == 1 && m[0].data == d && unpackText(m[0].data, back) && back == "CQ DE LY2ZZ K", "short frame: %zu messages", m.size());
        // every class carries its own length: a message of each size comes back
        for (size_t n : {1, 7, 9, 13, 18, 25, 31}) {
            const std::vector<uint8_t> e(n, 'a' + 1);
            const auto r = hear(nt::channel(modulate(Profile::Balanced, e), 3000, 3000, 5, 10, g));
            CHECK(r.size() == 1 && r[0].data == e, "%zu bytes through Balanced: %zu messages", n, r.size());
        }
    }
    {   // a receiver told to listen for one speed hears that speed and nothing else
        const auto fast = modulate(Profile::Fast, bytes("only fast"));
        std::vector<cf> y(12000 + fast.size() + 12000);
        for (size_t i = 0; i < fast.size(); i++) y[12000 + i] = fast[i];
        for (unsigned mask : {4u, 3u}) {
            Receiver rx(mask);
            for (size_t at = 0; at < y.size(); at += 4096) rx.push(&y[at], std::min<size_t>(4096, y.size() - at));
            const auto r = rx.take();
            CHECK(mask == 4 ? (r.size() == 1 && r[0].data == bytes("only fast")) : r.empty(), "speed mask %u: %zu messages", mask, r.size());
        }
    }
    {   // two frames, and noise alone
        const std::vector<uint8_t> big(100, 'x');
        const auto m = hear(nt::channel(modulate(Profile::Fast, big), 9000, 9000, -200, 10, g));
        CHECK(m.size() == 1 && m[0].data == big && m[0].frames == 2, "two frames");
        const auto z = hear(nt::channel(std::vector<cf>(48000 * 5), 0, 0, 0, 0, g));
        CHECK(z.empty(), "noise gave %zu messages", z.size());
    }
    if (fails) { std::printf("%d FAILED\n", fails); return 1; }
    std::printf("all good\n");
    return 0;
}
