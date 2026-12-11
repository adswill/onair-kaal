// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
//
// A frame of pure noise (random soft bits) must not run every level's LDPC decoder when the receiver asks it to stop
// at the first failed level: that is the cost of every false lock while searching.
#include "dect2/kaalm/multilevel.h"
#include "dect2/kaalm/ofdm.h"
#include "dect2/kaalm/profile.h"
#include <cstdio>
#include <random>

using namespace dect2::kaalm;

int main() {
    int checked = 0, fails = 0;
    for (ProfileId id : allProfiles()) {
        const BroadcastProfile& p = profileById(id);
        if (p.numLevels < 2) continue;
        const MultilevelMapper m(p, 0);
        if (m.levels().size() < 2) continue;
        OfdmFrame fr;
        // random soft bits (all zeros would be a valid all-zero codeword): what a lock on noise hands the decoder
        std::mt19937 rng(7);
        std::normal_distribution<float> nd(0.f, 1.f);
        fr.llr.resize(OfdmLayout(ofdmConfigFor(p)).bitsPerFrame());
        for (float& v : fr.llr) v = nd(rng);
        fr.snrDb = 0;
        SlotDecodeOptions opt;
        opt.aidedPasses = 0;
        const int all = (int)m.levels().size();
        const SlotDecode full = decodeSlotLevels(m, fr, all, opt, nullptr);
        opt.stopOnFail = true;
        const SlotDecode stop = decodeSlotLevels(m, fr, all, opt, nullptr);
        if (full.levelsRun != all || stop.levelsRun != 1 || stop.ok[0]) {
            printf("FAIL %s: levels %d, ran %d without and %d with stopOnFail\n", p.name, all, full.levelsRun, stop.levelsRun);
            fails++;
        }
        if (++checked >= 4) break;   // a few multi-level profiles are enough (each full decode of noise is the slow case)
    }
    printf("%d profiles checked\n", checked);
    if (checked == 0) { printf("FAIL: no multi-level profile\n"); return 1; }
    return fails ? 1 : 0;
}
