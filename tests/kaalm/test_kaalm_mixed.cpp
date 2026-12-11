// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Services with different rates on one channel (32 + 16 on a 2 x 24 channel, and so on): every service's audio comes through
// whole, pictures still arrive, and a mix that is too big is refused.
#include "dect2/kaalm/generator.h"
#include "dect2/kaalm/receiver.h"
#include <cmath>
#include <cstdio>

using namespace dect2::kaalm;
static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); g_fail++; } } while (0)

static void run(int rateIndex, const std::vector<int>& kbps) {
    const int N = (int)kbps.size();
    Generator g;
    g.setProfile(widthProfileId(N, rateIndex, SignalVariant::Strong));
    const BroadcastProfile& p = g.profile();
    CHECK(ratesFit(p, kbps), "%s: the mix should fit", p.name);
    const double seconds = 20;
    const size_t frames = (size_t)(seconds * 48000);
    for (int s = 0; s < N; s++) {
        SlotInput in;
        in.channels = 2;
        in.kbps = kbps[(size_t)s];
        in.name = "S" + std::to_string(s);
        const double hz = 300 + 170 * s;   // each service its own tone
        for (size_t t = 0; t < frames; t++) {
            const float v = 0.3f * (float)std::sin(2 * 3.14159265358979 * hz * (double)t / 48000);
            in.pcm.push_back(v);
            in.pcm.push_back(v);
        }
        g.setSlot(s, in);
    }
    Picture pic;
    pic.id = 1;
    for (int i = 0; i < 1500; i++) pic.data.push_back((uint8_t)(i * 7 + 3));
    g.setPictures({pic});
    const auto bb = g.renderBaseband();
    for (int want = 0; want < N; want++) {
        KaalmReceiver rx(p.id);
        rx.selectSlot(want);
        std::vector<float> audio;
        const size_t chunk = (size_t)(p.sampleRate / 4);
        for (size_t o = 0; o < bb.size(); o += chunk) {
            rx.feedBaseband(bb.data() + o, std::min(chunk, bb.size() - o));
            const auto a = rx.takeAudio();
            audio.insert(audio.end(), a.begin(), a.end());
        }
        const int ch = rx.audioChannels();
        CHECK(ch == (kbps[(size_t)want] >= 16 ? 2 : 1), "service %d: %d channels", want, ch);
        if (!ch || audio.size() < (size_t)(8 * 48000 * ch)) { CHECK(false, "service %d: almost no audio (%zu)", want, audio.size()); continue; }
        // how much of the last 6 seconds is this service's own tone
        const size_t n = 6 * 48000, from = audio.size() / (size_t)ch - n - 48000;
        double re = 0, im = 0, power = 0;
        const double hz = 300 + 170 * want;
        for (size_t t = 0; t < n; t++) {
            const double v = audio[(from + t) * (size_t)ch], a = 2 * 3.14159265358979 * hz * (double)t / 48000;
            re += v * std::cos(a); im += v * std::sin(a); power += v * v;
        }
        const double share = 2 * (re * re + im * im) / (double)n / (power + 1e-12);
        const KaalmSlotStatus& st = rx.status().slots[(size_t)want];
        printf("%s, service %d at %d kbit/s: tone %.2f, level %.3f, concealed %llu\n", p.name, want, kbps[(size_t)want], share, std::sqrt(power / (double)n), (unsigned long long)st.groupsConcealed);
        CHECK(share > 0.8 && std::sqrt(power / (double)n) > 0.1, "service %d: wrong or broken audio", want);
        CHECK(st.groupsConcealed == 0, "service %d: gaps", want);
        CHECK(!rx.pictures().empty() && rx.pictures()[0].data == pic.data, "service %d: no picture", want);
    }
}

int main() {
    // rate indices: 2 = 24, 3 = 16 kbit/s
    run(2, {32, 16});
    run(2, {16, 32});
    run(3, {24, 16, 8});
    run(0, {72, 32, 32});      // a high-rate service beside normal ones
    run(0, {32, 72});
    run(0, {72, 72, 72, 72, 32});   // five services, the most a high-rate channel takes
    run(kRate128, {128, 32});
    run(kRate256, {256, 72});   // the top rate beside a lower one
    run(kRate192, {192, 192});
    run(1, {72, 8, 8});        // 72 fits a 3 x 32 channel when the others are small
    const BroadcastProfile& p = profileById(widthProfileId(2, 2, SignalVariant::Strong));
    CHECK(!ratesFit(p, {32, 24}), "32 + 24 must not fit 2 x 24");
    CHECK(!ratesFit(p, {24}) && !ratesFit(p, {24, 7}), "wrong lists must not fit");
    printf(g_fail ? "FAILED (%d)\n" : "ok\n", g_fail);
    return g_fail ? 1 : 0;
}
