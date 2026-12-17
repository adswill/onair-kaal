// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The shared pool (ProtectionLevel::StrongPool): three services of 72 kbit/s whose KAVA packets share 85 % of their bytes go out at least 10 %
// narrower than the strong signal, and a receiver of the id finds the pool by itself and plays each service as the shared decoder does,
// sample for sample. Every superframe holds the sizes, then the packets.
#include "dect2/kaalm/receiver.h"
#include "music4_signal.h"
#include <cstdio>

using namespace dect2::kaalm;
using namespace kaalmtest;
static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); g_fail++; } } while (0)

int main() {
    if (!kHasMusic4) { printf("no music version 4 in this KAVA library: skipped\n"); return 0; }
    const int N = 3;
    const ProfileId id = widthProfileId(N, 0, SignalVariant::Strong);
    const BroadcastProfile strong = profileWithFamily(id, CodeFamily::Strong);
    const std::vector<LevelInfo> lv = poolLevels(id);
    CHECK(lv.size() == 1 && lv[0].level == ProtectionLevel::StrongPool, "the 3 x 72 strong id has one shared pool");
    CHECK(poolLevels(widthProfileId(1, 0, SignalVariant::Strong)).empty() && poolLevels(widthProfileId(N, 1, SignalVariant::Strong)).empty(), "one service, or 32 kbit/s: no pool");
    const BroadcastProfile p = profileWithLevel(id, ProtectionLevel::StrongPool);
    printf("%s: %.1f kHz, the strong signal %.1f kHz (%.1f %% narrower), %d carriers; pool %zu bytes per 1.36 s\n", p.name, p.widthHz() / 1000, strong.widthHz() / 1000,
           100 * (1 - p.widthHz() / strong.widthHz()), p.numCarriers, poolBytes(p));
    CHECK(p.widthHz() <= 0.9 * strong.widthHz(), "at least 10 %% narrower");
    CHECK(p.levels[0].axisBits == strong.levels[0].axisBits && p.levels[0].kb == strong.levels[0].kb, "the strong signal's code");
    CHECK(std::abs(ofdmConfigFor(p).centerHz - ofdmConfigFor(strong).centerHz) < 30, "the same centre");
    CHECK(ofdmConfigFor(profileWithLevel(widthProfileId(2, 0, SignalVariant::Strong), ProtectionLevel::StrongPool)).seed != ofdmConfigFor(p).seed, "each number of services its own sequences");

    // three songs that differ: one busy, one plain, one quiet
    const double T = p.superframeSeconds();
    const int SF = 9;
    std::vector<std::vector<float>> pcm;
    for (int s = 0; s < N; s++) {
        std::vector<float> m = music(SF * T, s);
        if (s == 1) for (size_t i = 0; i < m.size(); i++) m[i] += 0.05f * (float)std::sin(0.37 * (double)i) * (float)std::sin(0.0011 * (double)i);
        if (s == 2) for (float& v : m) v *= 0.05f;
        pcm.push_back(m);
    }
    Music4Pool pool(72, N, poolBytes(p));
    std::vector<const float*> in;
    for (auto& m : pcm) in.push_back(m.data());
    pool.push(in, pcm[0].size() / 2);
    pool.finish();
    std::vector<std::vector<std::vector<uint8_t>>> sets;
    for (std::vector<std::vector<uint8_t>> set; pool.pull(set);) sets.push_back(set);
    CHECK((int)sets.size() >= SF, "%zu sets", sets.size());
    sets.resize((size_t)SF);
    size_t share[N] = {};
    for (const auto& set : sets) {
        size_t t = 0;
        for (int s = 0; s < N; s++) { t += set[(size_t)s].size(); share[s] += set[(size_t)s].size(); }
        CHECK(t <= poolBytes(p), "a set of %zu bytes", t);
    }
    printf("bytes per packet: %zu / %zu / %zu\n", share[0] / SF, share[1] / SF, share[2] / SF);
    CHECK(share[2] < share[0] && share[2] < share[1], "the quiet service takes the least");

    Generator g;
    g.setProfile(id, ProtectionLevel::StrongPool);
    for (int s = 0; s < N; s++) {
        SlotInput si;
        si.pcm.assign((size_t)(SF * T * 48000) * 2, 0.f);
        si.name = "Pool " + std::to_string(s + 1);
        for (const auto& set : sets) { si.music4.insert(si.music4.end(), set[(size_t)s].begin(), set[(size_t)s].end()); si.music4Sizes.push_back((uint32_t)set[(size_t)s].size()); }
        g.setSlot(s, si);
    }
    CHECK(g.superframes() == SF, "%d superframes", g.superframes());
    std::vector<float> x(48000, 0.f);
    const std::vector<float> sig = g.render();
    x.insert(x.end(), sig.begin(), sig.end());
    x.insert(x.end(), 48000, 0.f);

    for (int s = 0; s < N; s++) {
        KaalmReceiver rx(id);
        rx.selectSlot(s);
        std::vector<float> got;
        for (size_t i = 0; i < x.size(); i += 4800) {
            rx.feed(x.data() + i, std::min<size_t>(4800, x.size() - i));
            const std::vector<float> a = rx.takeAudio();
            got.insert(got.end(), a.begin(), a.end());
        }
        const KaalmStatus& st = rx.status();
        CHECK(rx.profile().level == ProtectionLevel::StrongPool, "service %d: the receiver did not take the pool signal", s + 1);
        CHECK(!st.slots[(size_t)s].unsupported, "service %d: said it cannot play", s + 1);
        Music4Decoder d(72, true);
        std::vector<float> want;
        int first = -1;
        ControlBlock cb;
        if (rx.lastControl(cb)) first = (int)cb.superframe - (int)st.superframes + 1;
        for (int f = std::max(0, first); f < SF; f++) d.packet(sets[(size_t)f][(size_t)s].data(), sets[(size_t)f][(size_t)s].size());
        d.read(want);
        const size_t n = std::min(got.size(), want.size());
        printf("service %d: %llu superframes, first %d, %.2f s of sound, the decoder's own %.2f s\n", s + 1, (unsigned long long)st.superframes, first, got.size() / 96000.0, want.size() / 96000.0);
        CHECK(first == 0 && n > (size_t)(SF - 2) * 2 * kMusic4Frames, "service %d: too little sound", s + 1);
        CHECK(std::equal(want.begin(), want.begin() + (long)n, got.begin()), "service %d: not the shared decoder's own sound", s + 1);
        CHECK(st.slots[(size_t)s].groupsConcealed == 0, "service %d: %llu groups concealed", s + 1, (unsigned long long)st.slots[(size_t)s].groupsConcealed);
    }
    if (g_fail) { printf("%d FAILED\n", g_fail); return 1; }
    printf("OK\n");
    return 0;
}
