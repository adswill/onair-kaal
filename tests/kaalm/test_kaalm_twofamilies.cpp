// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Both KAAL-M code families (profile.h: CodeFamily) on the air: the sender sends either, the receiver finds out which by itself.
//  - a strong signal decodes end to end, and a receiver that only looks for the first family's seed never locks on it
//  - a first family signal decodes
//  - the sender changes family in the middle of a stream, both ways: the receiver follows
//  - noise alone gives no lock
//  - a first family signal locks on the very same search, at the same place, as with a receiver that looks for that seed only
#include "dect2/kaalm/generator.h"
#include "dect2/kaalm/receiver.h"
#include "hf_channel.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

using namespace dect2::kaalm;
static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); g_fail++; } } while (0)

namespace {
const char* nameOf(CodeFamily f) { return f == CodeFamily::Strong ? "strong" : "first"; }

std::vector<float> broadcast(ProfileId id, CodeFamily family, int sf) {
    Generator g;
    g.setProfile(id, family);
    const BroadcastProfile& p = g.profile();
    for (int s = 0; s < p.slots; s++) {
        SlotInput in;
        in.channels = p.stereo ? 2 : 1;
        in.pcm.resize((size_t)(p.superframeSeconds() * sf * 48000) * (size_t)in.channels);
        for (size_t i = 0; i < in.pcm.size(); i++) in.pcm[i] = 0.2f * (float)std::sin(2 * M_PI * 330 * (s + 1) * (double)(i / (size_t)in.channels) / 48000.0);
        in.name = "Two families"; in.callsign = "ABC12" + std::to_string(s);
        g.setSlot(s, in);
    }
    return g.render();
}

std::vector<float> noisy(const std::vector<float>& x, const BroadcastProfile& p, double snrDb, uint64_t seed) {
    kaalmtest::Watterson w;
    w.fs = p.sampleRate;
    kaalmtest::Rng rng(seed);
    const double rms = ofdmConfigFor(p).outRms;
    return kaalmtest::applyChannel(x, w, snrDb, p.channelHz(), rng, rms * rms);
}

void feed(KaalmReceiver& rx, const std::vector<float>& x, size_t from = 0) {
    for (size_t i = from; i < x.size(); i += 4800) rx.feed(x.data() + i, std::min<size_t>(4800, x.size() - i));
}

void endToEnd(ProfileId id, CodeFamily family, double snrDb) {
    const int SF = 6;
    const BroadcastProfile p = profileWithFamily(id, family);
    const std::vector<float> tx = broadcast(id, family, SF);
    const size_t frame = (size_t)OfdmLayout(ofdmConfigFor(p)).frameSamples();
    std::vector<float> in(4000, 0.f);
    in.insert(in.end(), tx.begin(), tx.end());
    in.insert(in.end(), frame, 0.f);
    in = noisy(in, p, snrDb, 11);
    KaalmReceiver rx(id);
    feed(rx, in);
    const KaalmSlotStatus& s = rx.status().slots[0];
    CHECK(rx.profile().family == family, "%s %s: taken for the other family", p.name, nameOf(family));
    CHECK(s.superframesFull >= (uint64_t)SF - 1 && s.name == "Two families", "%s %s: %llu of %d superframes, name '%s'", p.name, nameOf(family), (unsigned long long)s.superframesFull, SF, s.name.c_str());
    const std::vector<float> au = rx.takeAudio(0);
    double e = 0;
    for (float v : au) e += (double)v * v;
    CHECK(s.audioLayersOk == p.audioLayers && e > 1.0, "%s %s: %d of %d layers, audio energy %.2f", p.name, nameOf(family), s.audioLayersOk, p.audioLayers, e);
    // a stream that looks for one seed finds its own signal, and never a frame that decodes in the other one's
    const CodeFamily otherFamily = family == CodeFamily::First ? CodeFamily::Strong : CodeFamily::First;
    for (CodeFamily look : {family, otherFamily}) {
        const BroadcastProfile q = profileWithFamily(id, look);
        OfdmStream st(ofdmConfigFor(q));
        const MultilevelMapper map(q, 0);
        int decoded = 0;
        for (size_t i = 0; i < in.size(); i += 4800) st.feed(in.data() + i, std::min<size_t>(4800, in.size() - i));
        OfdmStreamFrame f;
        while (st.pop(f)) if (f.good) decoded += decodeSlotLevels(map, f.frame, 1, SlotDecodeOptions(), [&](const OfdmAid& a) { return st.refine(f, a); }).lv[0].allOk();
        if (look == family) CHECK(decoded >= SF - 1, "%s %s: own seed alone decodes %d", p.name, nameOf(family), decoded);
        else CHECK(decoded == 0, "%s %s: the other seed alone decodes %d", p.name, nameOf(family), decoded);
    }
    printf("%-28s %-6s at %4.1f dB: %llu/%d superframes\n", p.name, nameOf(family), snrDb, (unsigned long long)s.superframesFull, SF);
}

void familyChange(ProfileId id, CodeFamily a, CodeFamily b) {
    const int SF = 4, SF2 = 9;
    const BroadcastProfile& p = profileById(id);
    std::vector<float> in = broadcast(id, a, SF);
    const size_t change = in.size();
    const std::vector<float> second = broadcast(id, b, SF2);
    in.insert(in.end(), second.begin(), second.end());
    in.insert(in.end(), second.size() / SF2, 0.f);
    in = noisy(in, p, 25, 5);
    KaalmReceiver rx(id);
    feed(rx, std::vector<float>(in.begin(), in.begin() + (long)change));
    const uint64_t before = rx.status().slots[0].superframesFull;
    CHECK(before >= (uint64_t)SF - 2 && rx.profile().family == a, "%s: %llu superframes before the change", p.name, (unsigned long long)before);
    rx.takeAudio(0);
    feed(rx, in, change);
    const uint64_t after = rx.status().slots[0].superframesFull - before;
    // the receiver gives a lock three superframes without a control block before it searches again, and one more passes while it finds the new signal
    CHECK(rx.profile().family == b && after >= (uint64_t)SF2 - 5, "%s: %s to %s, %llu of %d superframes after the change", p.name, nameOf(a), nameOf(b), (unsigned long long)after, SF2);
    CHECK(rx.status().slots[0].audioLayersOk == p.audioLayers && !rx.takeAudio(0).empty(), "%s: audio after the change", p.name);
    printf("%-28s %s to %s: %llu/%d superframes after the change\n", p.name, nameOf(a), nameOf(b), (unsigned long long)after, SF2);
}

void noiseOnly(ProfileId id) {
    const BroadcastProfile& p = profileById(id);
    KaalmReceiver rx(id);
    kaalmtest::Rng rng(77);
    std::vector<float> x((size_t)(60.0 * p.sampleRate));
    for (float& v : x) v = 0.1f * (float)rng.gauss();
    int locked = 0;
    for (size_t i = 0; i < x.size(); i += 4800) { rx.feed(x.data() + i, std::min<size_t>(4800, x.size() - i)); locked += rx.status().locked; }
    CHECK(locked == 0 && rx.status().slots[0].superframesDecoded == 0, "%s: locked on noise in %d blocks", p.name, locked);
}

struct Lock { double seconds = -1; uint64_t start = 0; double cfo = 0; uint64_t searches = 0; bool second = false; };
// stream time fed until the first good frame, and where the lock was
Lock lockTime(const OfdmConfig& c, const OfdmConfig* other, const std::vector<float>& x) {
    OfdmStream st(c, other ? std::vector<OfdmConfig>{*other} : std::vector<OfdmConfig>{});
    OfdmStreamFrame f;
    Lock l;
    for (size_t i = 0; i < x.size(); i += 1200) {
        st.feed(x.data() + i, std::min<size_t>(1200, x.size() - i));
        while (st.pop(f))
            if (f.good) { l.seconds = (double)(i + 1200) / c.fs; l.start = f.startSample; l.cfo = f.cfoHz; l.searches = st.status().searches; l.second = f.signal == 1; return l; }
    }
    return l;
}

void sameLock(ProfileId id, double snrDb) {
    const BroadcastProfile& p = profileById(id);
    const OfdmConfig first = ofdmConfigFor(p), strong = ofdmConfigFor(profileWithFamily(id, CodeFamily::Strong));
    const std::vector<float> tx = broadcast(id, CodeFamily::First, 5);
    const size_t frame = tx.size() / 5;
    double worst = 0, sumOld = 0, sumBoth = 0;
    const int T = 8;
    for (int t = 0; t < T; t++) {   // tuned in at eight places of the superframe, after a little noise
        std::vector<float> in((size_t)first.fs / 2, 0.f);
        in.insert(in.end(), tx.begin() + (long)(frame * (size_t)t / T), tx.end());
        in = noisy(in, p, snrDb, 100 + (uint64_t)t);
        const Lock a = lockTime(first, nullptr, in), b = lockTime(first, &strong, in);
        CHECK(a.seconds > 0 && b.seconds > 0 && !b.second, "%s at %.0f dB, place %d: no lock or the wrong family", p.name, snrDb, t);
        CHECK(b.seconds <= a.seconds && a.start == b.start && a.cfo == b.cfo && a.searches == b.searches, "%s at %.0f dB, place %d: %.2f s with both seeds, %.2f s with one", p.name, snrDb, t, b.seconds, a.seconds);
        worst = std::max(worst, b.seconds - a.seconds); sumOld += a.seconds; sumBoth += b.seconds;
    }
    printf("%-28s at %4.1f dB: first good frame after %.2f s with one seed, %.2f s with both\n", p.name, snrDb, sumOld / T, sumBoth / T);
}

}  // namespace

int main() {
    const ProfileId s24 = widthProfileId(2, 2, SignalVariant::Strong), w24 = widthProfileId(2, 2, SignalVariant::Weak), one4 = widthProfileId(1, 5, SignalVariant::Strong),
                    one1 = widthProfileId(1, 7, SignalVariant::Strong);   // 17 carriers, the narrowest
    // the seeds are part of the signal format
    CHECK(ofdmConfigFor(profileById(s24)).seed == 0x4b41414du && ofdmConfigFor(profileWithFamily(s24, CodeFamily::Strong)).seed == 0x4b414153u, "seeds");
    for (CodeFamily f : {CodeFamily::First, CodeFamily::Strong}) {
        endToEnd(s24, f, 25);
        endToEnd(w24, f, 18);
        endToEnd(one4, f, 25);
        endToEnd(one1, f, 25);
        endToEnd(ProfileId::Layered2x24, f, 28);   // three levels
    }
    familyChange(s24, CodeFamily::First, CodeFamily::Strong);
    familyChange(s24, CodeFamily::Strong, CodeFamily::First);
    noiseOnly(s24);
    noiseOnly(one4);
    noiseOnly(one1);
    for (double snr : {12.0, 25.0}) { sameLock(s24, snr); sameLock(one4, snr); }
    sameLock(one1, 25);
    BroadcastProfile low = profileById(s24);
    low.levels[0].kb = kStrongMinKb - 1;
    CHECK(!familyAvailable(low, CodeFamily::Strong) && familyAvailable(low, CodeFamily::First), "a rate without a strong code");
    printf(g_fail ? "FAILED (%d)\n" : "ok\n", g_fail);
    return g_fail ? 1 : 0;
}
