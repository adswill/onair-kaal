// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The five protection levels of 16 kbit/s (docs/KAALM-LEVELS.md), sender side: the same payload at every level, Strong and Weak the strong family's own
// signals sample for sample, every level's signal, through noise and a carrier offset, decoded by a demodulator that is told the level, and by a receiver that is told
// 16 kbit/s only: it finds the level, follows a change of it, and says when a signal has a level of a later version.
#include "dect2/kaalm/generator.h"
#include "dect2/kaalm/ofdm_stream.h"
#include "dect2/kaalm/receiver.h"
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

std::vector<float> broadcast(ProtectionLevel level, int sf) {
    Generator g;
    g.setProfile(kStrong16, level);
    fill(g, sf);
    return g.render();
}

void feed(KaalmReceiver& rx, const std::vector<float>& x) {
    for (size_t i = 0; i < x.size(); i += 4800) rx.feed(x.data() + i, std::min<size_t>(4800, x.size() - i));
}

// The same as baseband with the channel centre at 0 Hz, the offset and the noise added there (real audio near DC folds at a negative offset).
void feedBaseband(KaalmReceiver& rx, const std::vector<float>& x, const BroadcastProfile& p, double cfoHz, double snrDb, kaalmtest::Rng& rng) {
    const OfdmConfig c = ofdmConfigFor(p);
    const double hz = cfoHz - (double)std::llround(c.centerHz * c.fftSize / c.fs) * c.fs / c.fftSize;
    std::vector<cf> z = analyticSignal(x.data(), x.size());
    double e = 0;
    for (const cf& v : z) e += std::norm(v);
    const double sd = std::sqrt(e / (double)z.size() * (c.fs / p.channelHz()) / std::pow(10.0, snrDb / 10) / 2);
    for (size_t i = 0; i < z.size(); i++) z[i] = z[i] * (cf)std::polar(1.0, 2 * M_PI * std::fmod(hz * (double)i / c.fs, 1.0)) + cf((float)(sd * rng.gauss()), (float)(sd * rng.gauss()));
    for (size_t i = 0; i < z.size(); i += 4800) rx.feedBaseband(z.data() + i, std::min<size_t>(4800, z.size() - i));
}

void blind(const LevelInfo& info, ProfileId opened, double cfoHz, bool baseband) {
    const int SF = 4;
    const BroadcastProfile p = profileWithLevel(kStrong16, info.level);
    std::vector<float> x = broadcast(info.level, SF);
    const size_t frame = x.size() / SF;
    x.erase(x.begin(), x.begin() + (long)(frame / 3));   // tuned in inside a superframe
    x.insert(x.end(), frame / 4, 0.f);
    const double rms = ofdmConfigFor(p).outRms, snr = info.neededCnDb + 2;
    kaalmtest::Rng rng(77);
    KaalmReceiver rx(opened);
    if (baseband) {
        feedBaseband(rx, x, p, cfoHz, snr, rng);
    } else {
        kaalmtest::Watterson w;
        w.cfoHz = cfoHz;
        feed(rx, kaalmtest::applyChannel(x, w, snr, p.channelHz(), rng, rms * rms));
    }
    const KaalmStatus& st = rx.status();
    CHECK(rx.profile().level == info.level && rx.profile().id == p.id, "%s, %+.0f Hz, %s: found level %d", info.name, cfoHz, baseband ? "baseband" : "audio", (int)rx.profile().level);
    CHECK(st.slots[0].superframesDecoded >= SF - 1 && st.slots[0].name == "Levels", "%s, %+.0f Hz, %s: %d superframes", info.name, cfoHz, baseband ? "baseband" : "audio", (int)st.slots[0].superframesDecoded);
    CHECK(std::fabs(st.cfoHz - cfoHz) < 3 && !st.newerFormat, "%s, %+.0f Hz, %s: offset %.1f, newer %d", info.name, cfoHz, baseband ? "baseband" : "audio", st.cfoHz, st.newerFormat);
}

void change() {
    std::vector<float> x = broadcast(ProtectionLevel::Strong, 3);
    for (ProtectionLevel l : {ProtectionLevel::ExtraWeak, ProtectionLevel::Weak}) { const std::vector<float> y = broadcast(l, 7); x.insert(x.end(), y.begin(), y.end()); }
    const size_t frame = x.size() / 17;
    KaalmReceiver rx(kStrong16);
    const struct { size_t end; ProtectionLevel level; } part[] = {{3, ProtectionLevel::Strong}, {10, ProtectionLevel::ExtraWeak}, {17, ProtectionLevel::Weak}};
    size_t at = 0;
    for (const auto& q : part) {
        const uint64_t before = rx.status().slots[0].superframesDecoded;
        for (; at < q.end * frame; at += 4800) rx.feed(x.data() + at, std::min<size_t>(4800, x.size() - at));
        CHECK(rx.profile().level == q.level && rx.status().slots[0].superframesDecoded > before, "change to level %d: at %d, %d superframes", (int)q.level, (int)rx.profile().level, (int)(rx.status().slots[0].superframesDecoded - before));
    }
    rx.reset();
    CHECK(rx.profile().id == kStrong16, "reset: not the id it was opened with");
}

void laterVersion() {
    OfdmConfig c = ofdmConfigFor(profileWithLevel(kStrong16, ProtectionLevel::Medium));
    for (int word : {0, 9}) {
        c.preambleWord = word;
        const OfdmModulator mod(c);
        kaalmtest::Rng rng(5);
        std::vector<float> x;
        for (int i = 0; i < 5; i++) {
            std::vector<uint8_t> bits(mod.layout().bitsPerFrame());
            for (auto& b : bits) b = (uint8_t)(rng.next() >> 20 & 1);
            const std::vector<float> f = mod.modulateFrame(bits);
            x.insert(x.end(), f.begin(), f.end());
        }
        kaalmtest::Watterson w;
        w.cfoHz = 700;
        x = kaalmtest::applyChannel(x, w, 12, c.numCarriers * 23.4375, rng, c.outRms * c.outRms);
        KaalmReceiver rx(kStrong16);
        feed(rx, x);
        CHECK(rx.status().newerFormat && rx.status().slots[0].superframesDecoded == 0, "word %d: not said to be newer", word);
    }
}

// A station of another level right beside the one tuned to (edges 200 Hz apart, so inside the offsets the search allows), equally strong and with its preamble first:
// the receiver takes the station it is tuned to.
void beside(ProtectionLevel wanted, ProtectionLevel neighbour) {
    Generator g, h;
    g.setProfile(kStrong16, wanted); h.setProfile(kStrong16, neighbour);
    fill(g, 5); fill(h, 5);
    const OfdmConfig a = ofdmConfigFor(g.profile()), b = ofdmConfigFor(h.profile());
    const std::vector<float> x = g.render(), y = h.render();
    const size_t F = (size_t)OfdmLayout(a).frameSamples();
    std::vector<float> in(x.begin() + (long)(F / 2), x.begin() + (long)(F / 2 + 3 * F));   // the next preamble comes half a frame later, the neighbour's after a fifth, 600 samples off our symbols
    const std::vector<cf> z = analyticSignal(y.data(), y.size());
    const double shift = a.centerHz + g.profile().channelHz() / 2 + 200 + h.profile().channelHz() / 2 - b.centerHz;
    for (size_t i = 0; i < in.size(); i++) in[i] += (float)(a.outRms / b.outRms) * (z[i + F * 4 / 5 + 600] * (cf)std::polar(1.0, 2 * M_PI * std::fmod(shift * (double)i / 48000, 1.0))).real();
    kaalmtest::Rng rng(77);
    in = kaalmtest::applyChannel(in, kaalmtest::Watterson{}, 20.5, g.profile().channelHz(), rng, a.outRms * a.outRms);
    KaalmReceiver rx(kStrong16);
    feed(rx, in);
    CHECK(rx.profile().level == wanted && std::fabs(rx.status().cfoHz) < 50 && rx.status().slots[0].superframesDecoded >= 2, "level %d beside %d: took level %d at %+.0f Hz, %d superframes",
          (int)wanted, (int)neighbour, (int)rx.profile().level, rx.status().cfoHz, (int)rx.status().slots[0].superframesDecoded);
}
}  // namespace

int main() {
    format();
    sameSignal(kStrong16, ProtectionLevel::Strong);
    sameSignal(kWeak16, ProtectionLevel::Weak);
    for (const LevelInfo& l : protectionLevels(kStrong16)) decodes(l);
    for (const LevelInfo& l : protectionLevels(kStrong16)) {
        blind(l, kStrong16, 1210, false);
        blind(l, kWeak16, -2300, true);
        blind(l, kStrong16, 4700, true);
    }
    change();
    laterVersion();
    beside(ProtectionLevel::ExtraStrong, ProtectionLevel::Strong);
    beside(ProtectionLevel::ExtraStrong, ProtectionLevel::Weak);
    beside(ProtectionLevel::Strong, ProtectionLevel::Weak);
    printf(g_fail ? "FAILED (%d)\n" : "ok\n", g_fail);
    return g_fail ? 1 : 0;
}
