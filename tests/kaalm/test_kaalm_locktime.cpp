// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Tuning in anywhere inside a superframe: the receiver decodes the first whole superframe that arrives, whichever code family is sent.
// A chance preamble match before the first real preamble (mostly the first family's) must not hide the real one for a superframe or more.
#include "dect2/kaalm/generator.h"
#include "dect2/kaalm/receiver.h"
#include "hf_channel.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

using namespace dect2::kaalm;
using namespace kaalmtest;

int main() {
    int fails = 0;
    const struct { ProfileId id; CodeFamily family; double snrDb; } cases[] = {
        {(ProfileId)20, CodeFamily::Strong, 16.6}, {(ProfileId)22, CodeFamily::Strong, 16.6}, {(ProfileId)20, CodeFamily::First, 16.6}, {(ProfileId)18, CodeFamily::First, 16.6}};
    for (const auto& c : cases) {
        Generator g;
        g.setProfile(c.id, c.family);
        const BroadcastProfile p = g.profile();
        const int kFrames = 4, kTrials = 12;
        SlotInput in;
        in.channels = p.stereo ? 2 : 1;
        in.pcm.assign((size_t)(p.superframeSeconds() * kFrames * 48000) * (size_t)in.channels, 0.f);
        Rng a(4);
        for (float& v : in.pcm) v = 0.05f * (float)a.gauss();
        in.name = "x";
        g.setSlot(0, in);
        const std::vector<float> x = g.render();
        const size_t F = x.size() / kFrames;
        const double rms = ofdmConfigFor(p).outRms;
        int late = 0, wrong = 0;
        double worst = 0;
        for (int t = 0; t < kTrials; t++) {
            const size_t off = F * (size_t)(2 * t + 1) / (2 * kTrials);
            Rng q(100 + (uint64_t)t);
            Watterson w;
            w.cfoHz = t % 2 ? 1210.7 : -230;
            const std::vector<float> y = applyChannel(std::vector<float>(x.begin() + (long)off, x.end()), w, c.snrDb, p.channelHz(), q, rms * rms);
            KaalmReceiver rx(c.id);
            const double due = (double)(F - off + F) / 48000;   // the end of the first whole superframe
            double at = 99;
            bool chance = false;   // a superframe was tried that is none
            for (size_t i = 0; i < y.size() && at > 90; i += 4800) {
                rx.feed(y.data() + i, std::min<size_t>(4800, y.size() - i));
                if (rx.status().slots[0].superframesDecoded) at = (double)(i + 4800) / 48000;
                else if (rx.status().superframes) chance = true;
            }
            worst = std::max(worst, at - due);
            if (at - due > 0.5) late++;
            if (chance) wrong++;
        }
        std::printf("%s, %s family: %d of %d late (%d tried a chance match), worst %.2f s after the first whole superframe\n", p.name,
                    c.family == CodeFamily::Strong ? "strong" : "first", late, kTrials, wrong, worst);
        if (late > 1 || wrong > 1) fails++;   // one in twelve: an offset where the chance match's frame ends before the real preamble has come
    }
    std::printf("%s\n", fails ? "FAIL" : "PASS");
    return fails ? 1 : 0;
}
