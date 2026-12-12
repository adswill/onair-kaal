// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The receiver averages its channel estimate over as wide an area as the channel allows (OfdmReceiver::smoothEstimate). In plain noise that
// is worth about 1 dB: the weak-signal variants, which needed 10 dB of band SNR, decode at 9 dB. Without the averaging they fail here.
#include "dect2/kaalm/generator.h"
#include "dect2/kaalm/receiver.h"
#include "hf_channel.h"
#include <algorithm>
#include <cmath>
#include <cstdio>

using namespace dect2::kaalm;
static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); g_fail++; } } while (0)

static std::vector<float> tone(double seconds, int ch, uint64_t seed) {
    const size_t n = (size_t)(seconds * 48000);
    std::vector<float> x(n * ch);
    kaalmtest::Rng rng(seed);
    double lp = 0;
    for (size_t i = 0; i < n; i++) {
        lp = 0.9 * lp + 0.1 * rng.gauss();
        const double v = 0.2 * std::sin(2 * M_PI * 330 * i / 48000.0) + 0.12 * lp;
        for (int c = 0; c < ch; c++) x[i * ch + c] = (float)v;
    }
    return x;
}

static void run(int rateIndex, double snrDb, bool fading, int sf) {
    Generator g;
    g.setProfile(widthProfileId(1, rateIndex, SignalVariant::Weak));
    const BroadcastProfile& p = g.profile();
    SlotInput in;
    in.channels = p.stereo ? 2 : 1;
    in.pcm = tone(p.superframeSeconds() * sf, in.channels, 7);
    in.name = "S"; in.callsign = "ABC123";
    g.setSlot(0, in);
    const std::vector<float> tx = g.render();
    const OfdmConfig oc = ofdmConfigFor(p);
    const OfdmLayout lay(oc);
    std::vector<float> x(4000 * (size_t)p.sampleRate / 48000, 0.f);
    x.insert(x.end(), tx.begin(), tx.end());
    x.insert(x.end(), (size_t)lay.frameSamples(), 0.f);
    kaalmtest::Watterson w;
    w.fs = p.sampleRate; w.fading = fading; w.dopplerHz = 0.5; w.delayMs = 1.0;
    kaalmtest::Rng rng(4242);
    const std::vector<float> y = kaalmtest::applyChannel(x, w, snrDb, lay.bandwidthHz(), rng, (double)oc.outRms * oc.outRms);
    KaalmReceiver rx(p.id);
    rx.selectSlot(0);
    for (size_t i = 0; i < y.size(); i += 4800) rx.feed(y.data() + i, std::min<size_t>(4800, y.size() - i));
    const KaalmSlotStatus& s = rx.status().slots[0];
    const uint64_t need = (uint64_t)std::ceil(0.95 * (sf - 1));
    printf("%-26s %s %4.1f dB: %llu of %d superframes\n", p.name, fading ? "fading" : "noise ", snrDb, (unsigned long long)s.levelOkCount[0], sf);
    CHECK(s.levelOkCount[0] >= need, "%s at %.1f dB: %llu of %d superframes decoded", p.name, snrDb, (unsigned long long)s.levelOkCount[0], sf);
}

int main() {
    run(1, 9.0, false, 16);    // 32 kbit/s weak: 10 dB without the averaging
    run(4, 9.0, false, 16);    // 8 kbit/s weak
    run(1, 17.0, true, 16);    // moderate fading must not get worse (17 dB before and after)
    if (g_fail) { printf("%d FAILED\n", g_fail); return 1; }
    printf("OK\n");
    return 0;
}
