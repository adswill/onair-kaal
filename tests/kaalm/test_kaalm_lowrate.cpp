// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Every mode of 8 kbit/s and below locks and decodes, on frequency and off it. A narrow band once lost to the empty space beside it in the
// preamble search, so several of these modes never decoded even a perfect signal.
#include "dect2/kaalm/generator.h"
#include "dect2/kaalm/receiver.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

using namespace dect2::kaalm;

int main() {
    const int SF = 6;
    int fail = 0;
    for (int ri = 4; ri <= 7; ri++)
        for (int v = 0; v < 2; v++) {
            Generator g;
            g.setProfile(widthProfileId(1, ri, (SignalVariant)v));
            const BroadcastProfile& p = g.profile();
            SlotInput in;
            in.channels = p.stereo ? 2 : 1;
            in.pcm.resize((size_t)(p.superframeSeconds() * SF * 48000) * (size_t)in.channels);
            std::srand(1);
            for (auto& s : in.pcm) s = (float)(std::rand() % 1000 - 500) / 3000.f;
            g.setSlot(0, in);
            auto bb = g.renderBaseband();
            bb.insert(bb.end(), (size_t)(p.superframeSeconds() * p.sampleRate), {0.f, 0.f});
            for (double offHz : {0.0, 137.0, -410.0}) {
                auto x = bb;
                for (size_t i = 0; i < x.size(); i++) x[i] *= std::polar(1.f, (float)(2 * M_PI * std::fmod(offHz * (double)i / p.sampleRate, 1.0)));
                KaalmReceiver rx(p.id);
                for (size_t o = 0; o < x.size(); o += 8192) rx.feedBaseband(x.data() + o, std::min<size_t>(8192, x.size() - o));
                const int ok = (int)rx.status().slots[0].superframesDecoded;
                const bool pass = ok >= SF - 1;
                printf("%-24s offset %5.0f Hz: %d of %d%s\n", p.name, offHz, ok, SF, pass ? "" : "  FAIL");
                fail += !pass;
            }
        }
    printf(fail ? "FAILED (%d)\n" : "ok\n", fail);
    return fail ? 1 : 0;
}
