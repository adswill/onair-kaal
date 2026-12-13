// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KAAL-HF messages and files: any symbols rebuild an item, late tuning in, losses, mixed speeds, damaged packets, and one run through the modem.
#include "dect2/kaalhf/carousel.h"
#include <chrono>
#include <cstdio>
#include <random>
using namespace dect2::kaalhf;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)

static Item fileItem(size_t n, unsigned seed) {
    Item it; it.type = Item::Type::File; it.callsign = "KAAL1"; it.station = "Test station"; it.name = "programme.pdf";
    std::mt19937 g(seed);
    for (size_t i = 0; i < n; i++) it.data.push_back((uint8_t)g());
    return it;
}
static Item textItem(const std::string& t) { Item it; it.callsign = "KAAL1"; it.data.assign(t.begin(), t.end()); return it; }
static bool same(const Item& a, const Item& b) { return a.type == b.type && a.callsign == b.callsign && a.station == b.station && a.name == b.name && a.data == b.data; }
// a burst's frames as the modem would hand them over
static std::vector<std::vector<uint8_t>> cut(const std::vector<uint8_t>& d, Speed s) {
    std::vector<std::vector<uint8_t>> o;
    const size_t p = (size_t)framePayloadBytes(s);
    for (size_t at = 0; at < d.size(); at += p) o.emplace_back(d.begin() + (long)at, d.begin() + (long)std::min(d.size(), at + p));
    return o;
}

int main() {
    const Speed all[4] = {Speed::VeryWeak, Speed::Weak, Speed::Normal, Speed::Fast};
    for (Speed s : all) {   // a burst fills exactly its frames: no extra one for the end mark
        Carousel c; c.set({textItem("hello"), fileItem(3000, 1)});
        const int F = burstFrames(s);
        KaalHfModulator m(s);
        const size_t got = m.frames(c.burst(s, F)).size();
        CHECK((int)got == F, "%s: %zu frames for %d", params(s).name, got, F);
        std::printf("%s: %d symbols per frame, burst of %d frames\n", params(s).name, symbolsPerFrame(s), F);
    }
    for (size_t n : {size_t(0), size_t(1), size_t(700), size_t(48 * 1024)}) {   // 30 % lost, tuned in late, speeds mixed
        const Item f = fileItem(n, (unsigned)n + 2);
        Carousel c; c.set({f});
        std::mt19937 g(5);
        for (int i = 0; i < 37; i++) c.burst(Speed::Normal, 5);
        Collector r;
        int heard = 0, total = 0;
        std::shared_ptr<const Item> done, got;
        const auto t0 = std::chrono::steady_clock::now();
        for (int b = 0; b < 4000 && !got; b++) {
            const Speed s = all[b % 4];
            for (const auto& p : cut(c.burst(s, 3), s)) {
                if (got || g() % 10 < 3) continue;
                heard += symbolsPerFrame(s);
                CHECK(r.add(p, done), "packet refused");
                if (done) got = done;
            }
            total++;
        }
        const double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        CHECK(got && same(*got, f), "%zu bytes: not rebuilt", n);
        const int K = (int)c.symbols(0);
        std::printf("%zu bytes: %d symbols needed, %d heard, %.2f s of work\n", n, K, heard, sec);
        CHECK(heard <= K + 25 + 12, "%zu bytes: %d symbols heard for %d", n, heard, K);
    }
    {   // a message and a file together: both arrive, the message first; changing the message leaves the file's progress alone
        Carousel c; c.set({textItem("First message"), fileItem(5000, 9)});
        Collector r; std::shared_ptr<const Item> d; std::vector<Item> got;
        auto run = [&](int bursts) { for (int i = 0; i < bursts; i++) for (const auto& p : cut(c.burst(Speed::Weak, 16), Speed::Weak)) { r.add(p, d); if (d) got.push_back(*d); } };
        run(2);
        CHECK(got.size() == 1 && got[0].text() == "First message", "the message is not first");
        const uint64_t before = c.sent(1);
        c.set({textItem("Second message, \xc4\x85\xc4\x8d"), fileItem(5000, 9)});
        CHECK(c.sent(1) == before, "the file started over");
        run(10);
        CHECK(got.size() == 3, "%zu items", got.size());
        CHECK(r.progress().size() == 3 && r.progress()[0].done, "progress");
    }
    {   // a wrong symbol that slipped through: the item is not delivered damaged, and comes good later
        const Item f = fileItem(900, 4);
        Carousel c; c.set({f});
        Collector r; std::shared_ptr<const Item> d, got;
        auto p = cut(c.burst(Speed::Weak, 1), Speed::Weak)[0];
        p[10] ^= 4; r.add(p, d);
        for (int i = 0; i < 20 && !got; i++) for (const auto& q : cut(c.burst(Speed::Weak, 8), Speed::Weak)) { r.add(q, d); if (d && !got) got = d; }
        CHECK(got && same(*got, f), "after a wrong symbol");
        std::mt19937 g(8);
        for (int i = 0; i < 20000; i++) { std::vector<uint8_t> z(g() % 120); for (auto& v : z) v = (uint8_t)g(); if (!z.empty() && i % 2) z[0] = 0x10; r.add(z, d); CHECK(!d, "noise became an item"); }
    }
    {   // symbol numbers start over after 65535
        Carousel c; const Item f = fileItem(400, 6); c.set({f});
        while (c.sent(0) < 65530) c.burst(Speed::Fast, 20);
        Collector r; std::shared_ptr<const Item> d, got;
        for (int i = 0; i < 8; i++) for (const auto& q : cut(c.burst(Speed::Weak, 8), Speed::Weak)) { r.add(q, d); if (d) got = d; }
        CHECK(got && same(*got, f), "after the numbers start over");
    }
    for (Speed s : {Speed::Weak, Speed::Normal, Speed::Fast}) {   // through the modem, tuned in half-way through the first burst
        Carousel c; const Item t = textItem("KAAL-HF test message"), f = fileItem(1200, 3); c.set({t, f});
        std::vector<cf> air;
        for (int b = 0; b < 4; b++) {
            const auto x = KaalHfModulator(s).modulate(c.burst(s, s == Speed::Weak ? 16 : 5));
            air.insert(air.end(), x.begin(), x.end());
            air.resize(air.size() + 24000);
        }
        std::mt19937 g(1); std::normal_distribution<float> nd(0, 0.3f);
        for (auto& v : air) v += cf(nd(g), nd(g));
        KaalHfReceiver rx; Collector r; std::shared_ptr<const Item> d; int got = 0;
        rx.push(air.data() + 48000, air.size() - 48000); rx.flush();
        for (const auto& fr : rx.take()) if (fr.crcOk) { r.add(fr.payload, d); if (d) { got++; CHECK(same(*d, d->type == Item::Type::Text ? t : f), "wrong item"); } }
        std::printf("%s over the air: %d of 2 items in %.0f s\n", params(s).name, got, air.size() / 48000.0);
        CHECK(got == 2, "%s: %d of 2 items", params(s).name, got);
    }
    if (fails) { std::printf("%d FAILED\n", fails); return 1; }
    std::printf("all good\n");
    return 0;
}
