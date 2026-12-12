// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// A 5 kB picture arrives whole through transmitter and receiver, from 8 kbit/s up, and sooner with more stations.
#include "dect2/kaalm/generator.h"
#include "dect2/kaalm/framing.h"
#include "dect2/kaalm/receiver.h"
#include <cstdio>

using namespace dect2::kaalm;
static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); g_fail++; } } while (0)

// seconds of signal until the picture is complete; -1: never within `limit`
static double arrival(int stations, int rateIndex, double limit, SignalVariant v) {
    Generator g;
    g.setProfile(widthProfileId(stations, rateIndex, v));
    const BroadcastProfile& p = g.profile();
    const double step = p.superframeSeconds();
    const int SF = (int)(limit / step) + 1;
    for (int s = 0; s < p.slots; s++) {
        SlotInput in;
        in.channels = p.stereo ? 2 : 1;
        in.pcm.assign((size_t)(step * SF * 48000) * (size_t)in.channels, 0.05f);
        in.name = "S" + std::to_string(s);
        g.setSlot(s, in);
    }
    Picture pic;
    pic.id = 1;
    for (int i = 0; i < 5000; i++) pic.data.push_back((uint8_t)(i * 7 + 3));
    g.setPictures({pic});
    const auto bb = g.renderBaseband();
    KaalmReceiver rx(p.id);
    const size_t chunk = (size_t)(p.sampleRate / 4);
    for (size_t o = 0; o < bb.size(); o += chunk) {
        rx.feedBaseband(bb.data() + o, std::min(chunk, bb.size() - o));
        const auto got = rx.pictures();
        if (!got.empty()) {
            CHECK(got[0].data == pic.data, "%s: the picture arrived changed", p.name);
            return (double)(o + chunk) / p.sampleRate;
        }
    }
    return -1;
}

int main() {
    struct Case { int stations, rateIndex; double within; const char* what; SignalVariant v = SignalVariant::Strong; };
    // rate indices: 1 = 32, 2 = 24, 3 = 16, 4 = 8 kbit/s
    const Case cases[] = {{1, 1, 18, "1 x 32"}, {4, 1, 8, "4 x 32"}, {1, 2, 30, "1 x 24"}, {1, 3, 30, "1 x 16"}, {5, 3, 10, "5 x 16"}, {1, 4, 70, "1 x 8"}};
    for (const Case& c : cases) {
        const double t = arrival(c.stations, c.rateIndex, c.within, c.v);
        printf("%s kbit/s: 5 kB picture after %.1f s (limit %.0f s)\n", c.what, t, c.within);
        CHECK(t >= 0, "%s kbit/s: no picture within %.0f s", c.what, c.within);
    }
    {   // a station that runs for days sends a new cover and lyrics with every track: the receiver keeps the newest ones only
        PictureAssembler pa;
        for (uint16_t id = 1; id <= 300; id++) {
            Picture pic;
            pic.id = id;
            pic.title = "t" + std::to_string(id);
            pic.data.assign(600, (uint8_t)id);
            for (const auto& r : pictureRecords({pic})) pa.addRecord(r.data());
        }
        const auto got = pa.pictures();
        CHECK(pa.completeCount() == 300, "completions counted %zu of 300", pa.completeCount());
        CHECK(got.size() <= 64, "kept %zu pictures (limit 64)", got.size());
        CHECK(!got.empty() && got.back().id == 300 && got.back().data == std::vector<uint8_t>(600, (uint8_t)300), "the newest picture is missing");
    }
    printf(g_fail ? "FAILED (%d)\n" : "ok\n", g_fail);
    return g_fail ? 1 : 0;
}
