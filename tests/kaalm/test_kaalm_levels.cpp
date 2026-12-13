// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The five protection levels of 16 kbit/s (docs/KAALM-LEVELS.md), sender side: the same payload at every level, Strong and Weak the strong family's own
// signals sample for sample, and every level's signal, through noise and a carrier offset, decoded by a demodulator that is told the level.
#include "dect2/kaalm/generator.h"
#include "dect2/kaalm/ofdm_stream.h"
#include "hf_channel.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <vector>

using namespace dect2::kaalm;
static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); g_fail++; } } while (0)

namespace {
const ProfileId kStrong16 = widthProfileId(1, 3, SignalVariant::Strong), kWeak16 = widthProfileId(1, 3, SignalVariant::Weak);

void fill(Generator& g, int sf) {
    const BroadcastProfile& p = g.profile();
    SlotInput in;
    in.channels = p.stereo ? 2 : 1;
    in.pcm.resize((size_t)(p.superframeSeconds() * sf * 48000) * (size_t)in.channels);
    for (size_t i = 0; i < in.pcm.size(); i++) in.pcm[i] = 0.2f * (float)std::sin(2 * M_PI * 330 * (double)(i / (size_t)in.channels) / 48000.0);
    in.name = "Levels"; in.callsign = "ABC12";
    g.setSlot(0, in);
}

void format() {
    const std::vector<LevelInfo> all = protectionLevels(kStrong16);
    const int carriers[5] = {183, 203, 304, 455, 837};
    CHECK(all.size() == 5 && protectionLevels(kWeak16).size() == 5 && protectionLevels(widthProfileId(1, 1, SignalVariant::Strong)).empty(), "%zu levels", all.size());
    const BroadcastProfile ref = profileWithFamily(kStrong16, CodeFamily::Strong);
    const ProfileBudget rb = computeBudget(ref);
    const SlotPayloadLayout rl = slotPayloadLayout(ref, rb.slots[0]);
    for (size_t i = 0; i < all.size() && i < 5; i++) {
        const BroadcastProfile p = profileWithLevel(kStrong16, all[i].level), q = profileWithLevel(kWeak16, all[i].level);
        CHECK(p.level == all[i].level && q.id == p.id && q.numCarriers == p.numCarriers, "%s: not the same from both ids", all[i].name);
        CHECK(p.numCarriers == carriers[i] && p.sampleRate == 48000 && std::fabs(all[i].widthHz - carriers[i] * 23.4375) < 1e-6, "%s: %d carriers", all[i].name, p.numCarriers);
        CHECK(i == 0 || (all[i].widthHz > all[i - 1].widthHz && all[i].neededCnDb < all[i - 1].neededCnDb), "%s: order", all[i].name);
        const ProfileBudget b = computeBudget(p);
        const SlotPayloadLayout l = slotPayloadLayout(p, b.slots[0]);
        CHECK(l.fits && l.audioBytes == rl.audioBytes && l.pictureBytes == rl.pictureBytes, "%s: audio %zu (%zu), pictures %zu (%zu) bytes", all[i].name, l.audioBytes, rl.audioBytes, l.pictureBytes, rl.pictureBytes);
        // the core of the preamble: the fixed sequence times the level's word
        const OfdmLayout L(ofdmConfigFor(p));
        if (p.preambleWord < 0) continue;
        for (int j = 0; j + 1 < kCoreCarriers; j++) {
            const int k = L.coreCarrier() + j, w = std::popcount((unsigned)(p.preambleWord & (j % kCoreWords))) & 1 ? -1 : 1;
            if ((L.preambleValue(k).real() * L.preambleValue(k + 1).real() > 0 ? 1 : -1) != coreSign(j) * w) { CHECK(false, "%s: core pair %d", all[i].name, j); break; }
        }
    }
    CHECK(profileWithFamily(kStrong16, CodeFamily::Strong).level == ProtectionLevel::Standard && ofdmConfigFor(ref).preambleWord < 0, "the default changed");
    bool threw = false;
    try { profileWithLevel(widthProfileId(1, 1, SignalVariant::Strong), ProtectionLevel::Medium); } catch (const std::invalid_argument&) { threw = true; }
    CHECK(threw, "a level of a rate that has none");
}

void sameSignal(ProfileId id, ProtectionLevel level) {
    Generator a, b;
    a.setProfile(id, CodeFamily::Strong);
    b.setProfile(id, level);
    fill(a, 2); fill(b, 2);
    CHECK(a.render() == b.render(), "%s: not the family's own signal", a.profile().name);
}

void decodes(const LevelInfo& info) {
    const int SF = 5;
    Generator g;
    g.setProfile(kStrong16, info.level);
    const BroadcastProfile p = g.profile();
    fill(g, SF);
    std::vector<float> x = g.render();
    const size_t frame = x.size() / SF;
    x.insert(x.begin(), 4000, 0.f);
    x.insert(x.end(), frame, 0.f);
    kaalmtest::Watterson w;
    w.cfoHz = 410;
    kaalmtest::Rng rng(31);
    const double rms = ofdmConfigFor(p).outRms, snr = info.neededCnDb + 2;
    x = kaalmtest::applyChannel(x, w, snr, p.channelHz(), rng, rms * rms);
    OfdmStream st(ofdmConfigFor(p));
    const MultilevelMapper map(p, 0);
    int right = 0;
    for (size_t i = 0; i < x.size(); i += 4800) st.feed(x.data() + i, std::min<size_t>(4800, x.size() - i));
    OfdmStreamFrame f;
    while (st.pop(f)) {
        if (!f.good) continue;
        const SlotDecode d = decodeSlotLevels(map, f.frame, 1, SlotDecodeOptions(), [&](const OfdmAid& a) { return st.refine(f, a); });
        ControlBlock cb;
        if (d.lv[0].allOk() && ControlBlock::unpack(d.lv[0].infoBytes.data(), cb) && cb.slotName == "Levels" && cb.profile == (uint8_t)p.id) right++;
    }
    CHECK(right >= SF - 1, "%s: %d of %d superframes", info.name, right, SF);
    printf("%-13s %5.2f kHz at %4.1f dB: %d/%d superframes\n", info.name, info.widthHz / 1e3, snr, right, SF);
}
}  // namespace

int main() {
    format();
    sameSignal(kStrong16, ProtectionLevel::Strong);
    sameSignal(kWeak16, ProtectionLevel::Weak);
    for (const LevelInfo& l : protectionLevels(kStrong16)) decodes(l);
    printf(g_fail ? "FAILED (%d)\n" : "ok\n", g_fail);
    return g_fail ? 1 : 0;
}
