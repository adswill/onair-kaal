// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The waterfall imprint: the letters are there, and the signal still decodes without a single bad block.
#include "dect2/kaalm/generator.h"
#include "dect2/kaalm/imprint.h"
#include "dect2/kaalm/receiver.h"
#include <algorithm>
#include <cstdio>

using namespace dect2::kaalm;
static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); g_fail++; } } while (0)

int main() {
    CHECK(imprintClean("  kaal fm! ") == "KAAL FM!", "clean: %s", imprintClean("  kaal fm! ").c_str());
    CHECK(imprintClean("abcdefghijklm").size() == (size_t)kImprintMaxChars, "too long");
    CHECK(imprintClean("\xc3\xa9#").empty(), "characters without a shape");
    float lo = 1, hi = 0;
    for (int t = 0; t < 200; t++)
        for (int x = 0; x < 200; x++) {
            const float g = imprintGain("KAAL", x / 200.f, t * 0.05);
            lo = std::min(lo, g);
            hi = std::max(hi, g);
        }
    CHECK(lo < 0.8f && lo > 0.7f && hi == 1.f, "gain %.2f .. %.2f", lo, hi);
    CHECK(imprintGain("", 0.5f, 3) == 1.f, "no text, no change");

    Generator g;
    g.setProfile(widthProfileId(2, 1, SignalVariant::Strong));
    g.setImprint("KAAL");
    const BroadcastProfile& p = g.profile();
    for (int s = 0; s < 2; s++) {
        SlotInput in;
        in.channels = 2;
        in.pcm.assign((size_t)(15 * 48000) * 2, 0.f);
        g.setSlot(s, in);
    }
    const auto bb = g.renderBaseband();
    KaalmReceiver rx(p.id);
    for (size_t o = 0; o < bb.size(); o += 4096) rx.feedBaseband(bb.data() + o, std::min<size_t>(4096, bb.size() - o));
    const auto& st = rx.status().slots[0];
    CHECK(st.codewordsOk > 20 && st.codewordsBad == 0, "ok %llu bad %llu", (unsigned long long)st.codewordsOk, (unsigned long long)st.codewordsBad);
    if (g_fail) return 1;
    printf("kaalm_imprint: all passed\n");
}
