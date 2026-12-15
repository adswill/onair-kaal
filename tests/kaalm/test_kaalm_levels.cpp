// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The protection levels of every bitrate that has them (docs/KAALM-LEVELS.md), sender side: the same payload at every level, Strong and Weak the strong family's own
// signals sample for sample, every level's signal, through noise and a carrier offset, decoded by a demodulator that is told the level, and by a receiver that is told
// the bitrate only: it finds the level, follows a change of it, and says when a signal has a level of a later version.
#include "dect2/kaalm/m2.h"
#include "dect2/kaalm/generator.h"
#include "dect2/kaalm/ofdm_stream.h"
#include "dect2/kaalm/receiver.h"
#include "hf_channel.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <vector>

using namespace dect2::kaalm;
static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); g_fail++; } } while (0)

namespace {
// A bitrate with levels: its index in kWidthRates, the carriers of its levels (0: no such level).
struct Rate { int kbps, index, carriers[6]; ProfileId strong() const { return widthProfileId(1, index, SignalVariant::Strong); } ProfileId weak() const { return widthProfileId(1, index, SignalVariant::Weak); } };
const Rate kRates[] = {{32, 1, {348, 386, 386, 578, 742, 0}}, {16, 3, {177, 197, 197, 294, 440, 811}}, {8, 4, {88, 98, 98, 146, 187, 400}}, {4, 5, {43, 47, 47, 70, 89, 189}}};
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

void format(const Rate& rate) {
    const ProfileId kStrong = rate.strong(), kWeak = rate.weak();
    const std::vector<LevelInfo> all = protectionLevels(kStrong);
    std::vector<int> carriers;
    for (int k : rate.carriers) if (k) carriers.push_back(k);
    CHECK(all.size() == carriers.size() && protectionLevels(kWeak).size() == all.size(), "%d kbit/s: %zu levels", rate.kbps, all.size());
    const BroadcastProfile ref = profileWithFamily(kStrong, CodeFamily::Strong);
    const ProfileBudget rb = computeBudget(ref);
    const SlotPayloadLayout rl = slotPayloadLayout(ref, rb.slots[0]);
    for (size_t i = 0; i < all.size() && i < carriers.size(); i++) {
        const BroadcastProfile p = profileWithLevel(kStrong, all[i].level), q = profileWithLevel(kWeak, all[i].level);
        CHECK(p.level == all[i].level && q.id == p.id && q.numCarriers == p.numCarriers, "%s: not the same from both ids", all[i].name);
        CHECK(p.numCarriers == carriers[i] && p.sampleRate == variantSampleRate(carriers[i]) && all[i].sampleRate == p.sampleRate && all[i].realAudio == (p.sampleRate == 48000) && std::fabs(all[i].widthHz - carriers[i] * 23.4375) < 1e-6, "%s: %d carriers", all[i].name, p.numCarriers);
        CHECK(i == 0 || ((all[i].widthHz > all[i - 1].widthHz || (all[i].level == ProtectionLevel::StrongRings && all[i].widthHz == all[i - 1].widthHz)) && all[i].neededCnDb < all[i - 1].neededCnDb), "%s: order", all[i].name);
        const ProfileBudget b = computeBudget(p);
        const SlotPayloadLayout l = slotPayloadLayout(p, b.slots[0]);
        CHECK(l.fits && l.audioBytes == rl.audioBytes && l.pictureBytes == rl.pictureBytes, "%s: audio %zu (%zu), pictures %zu (%zu) bytes", all[i].name, l.audioBytes, rl.audioBytes, l.pictureBytes, rl.pictureBytes);
        CHECK(p.superframeSeconds() == ref.superframeSeconds() && (double)b.frameSamples / p.sampleRate == p.superframeSeconds(), "%d kbit/s, %s: a superframe of %.3f s, not %.3f", rate.kbps, all[i].name, (double)b.frameSamples / p.sampleRate, ref.superframeSeconds());
        // the core of the preamble: the fixed sequence times the level's word
        const OfdmLayout L(ofdmConfigFor(p));
        if (p.preambleWord < 0) continue;
        for (int j = 0; j + 1 < p.coreCarriers; j++) {
            const int k = L.coreCarrier() + j, w = std::popcount((unsigned)(p.preambleWord & (j % kCoreWords))) & 1 ? -1 : 1;
            if ((L.preambleValue(k).real() * L.preambleValue(k + 1).real() > 0 ? 1 : -1) != coreSign(L.cfg().coreSeed, j) * w) { CHECK(false, "%s: core pair %d", all[i].name, j); break; }
        }
    }
    CHECK(profileWithFamily(kStrong, CodeFamily::Strong).level == ProtectionLevel::Standard && ofdmConfigFor(ref).preambleWord < 0, "the default changed");
}

void noLevels() {
    const ProfileId none = widthProfileId(1, 2, SignalVariant::Strong);   // 24 kbit/s
    CHECK(protectionLevels(none).empty(), "levels of 24 kbit/s");
    bool threw = false;
    try { profileWithLevel(none, ProtectionLevel::Medium); } catch (const std::invalid_argument&) { threw = true; }
    CHECK(threw, "a level of a rate that has none");
}

void sameSignal(ProfileId id, ProtectionLevel level) {
    Generator a, b;
    a.setProfile(id, CodeFamily::Strong);
    b.setProfile(id, level);
    fill(a, 2); fill(b, 2);
    CHECK(a.render() == b.render(), "%s: not the family's own signal", a.profile().name);
}

void decodes(const Rate& rate, const LevelInfo& info) {
    const int SF = 5;
    Generator g;
    g.setProfile(rate.strong(), info.level);
    const BroadcastProfile p = g.profile();
    fill(g, SF);
    std::vector<float> x = g.render();
    const size_t frame = x.size() / SF;
    x.insert(x.begin(), 4000, 0.f);
    x.insert(x.end(), frame, 0.f);
    kaalmtest::Watterson w;
    w.fs = p.sampleRate;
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
        SlotDecode d = decodeSlotLevels(map, f.frame, 1, SlotDecodeOptions(), [&](const OfdmAid& a) { return st.refine(f, a); });
        ControlBlock cb;
        if (d.lv[0].allOk() && openPiece(d.lv[0].infoBytes.data(), d.lv[0].infoBytes.size(), p.controlBytes() - 2) && ControlBlock::unpack(d.lv[0].infoBytes.data(), cb) && cb.slotName == "Levels" && cb.profile == (uint8_t)p.id) right++;
    }
    CHECK(right >= SF - 1, "%d kbit/s, %s: %d of %d superframes", rate.kbps, info.name, right, SF);
    printf("%2d kbit/s, %-13s %5.2f kHz at %4.1f dB: %d/%d superframes\n", rate.kbps, info.name, info.widthHz / 1e3, snr, right, SF);
}

std::vector<float> broadcast(ProfileId id, ProtectionLevel level, int sf) {
    Generator g;
    g.setProfile(id, level);
    fill(g, sf);
    return g.render();
}

void feed(KaalmReceiver& rx, const std::vector<float>& x) {
    for (size_t i = 0; i < x.size(); i += 4800) rx.feed(x.data() + i, std::min<size_t>(4800, x.size() - i));
}

// The same signal at `to` samples per second (a power of two times or part of `from`), with nothing above cutHz.
std::vector<float> resampled(const std::vector<float>& x, int from, int to, double cutHz) {
    size_t n = 1;
    while (n < x.size()) n *= 2;
    std::vector<cf> s(n, cf(0, 0));
    for (size_t i = 0; i < x.size(); i++) s[i] = x[i];
    fft(s, false);
    const size_t m = n * (size_t)to / (size_t)from;
    std::vector<cf> t(m, cf(0, 0));
    for (size_t i = 1; i < std::min(n, m) / 2 && (double)i * from / (double)n < cutHz; i++) { t[i] = s[i]; t[m - i] = s[n - i]; }
    fft(t, true);
    std::vector<float> y(x.size() * (size_t)to / (size_t)from);
    double a = 0, b = 0;
    for (const cf& v : s) a += std::norm(v);
    for (size_t i = 1; i < std::min(n, m) / 2 && (double)i * from / (double)n < cutHz; i++) b += 2 * std::norm(s[i]);
    double in = 0, out = 0;   // fft() scaling does not matter: the power is set from the share of the spectrum that was kept
    for (float v : x) in += (double)v * v / (double)x.size();
    for (size_t i = 0; i < y.size(); i++) { y[i] = t[i].real(); out += (double)y[i] * y[i] / (double)y.size(); }
    for (float& v : y) v *= (float)std::sqrt(in * (b / a) / out);
    return y;
}

// The same as baseband with the channel centre at 0 Hz, the offset and the noise added there (real audio near DC folds at a negative offset).
void feedBaseband(KaalmReceiver& rx, const std::vector<float>& x, const BroadcastProfile& p, double cfoHz, double snrDb, kaalmtest::Rng& rng, double fs) {   // x at fs
    const OfdmConfig c = ofdmConfigFor(p);
    const double hz = cfoHz - (double)std::llround(c.centerHz * c.fftSize / c.fs) * c.fs / c.fftSize;
    std::vector<cf> z = analyticSignal(x.data(), x.size());
    double e = 0;
    for (const cf& v : z) e += std::norm(v);
    const double sd = std::sqrt(e / (double)z.size() * (fs / p.channelHz()) / std::pow(10.0, snrDb / 10) / 2);
    for (size_t i = 0; i < z.size(); i++) z[i] = z[i] * (cf)std::polar(1.0, 2 * M_PI * std::fmod(hz * (double)i / fs, 1.0)) + cf((float)(sd * rng.gauss()), (float)(sd * rng.gauss()));
    for (size_t i = 0; i < z.size(); i += 4800) rx.feedBaseband(z.data() + i, std::min<size_t>(4800, z.size() - i));
}

void blind(const Rate& rate, const LevelInfo& info, ProfileId opened, double cfoHz, bool baseband, int fs = 0) {   // fs: the receiver's (0: the signal's)
    const int SF = 4;
    const BroadcastProfile p = profileWithLevel(rate.strong(), info.level);
    std::vector<float> x = broadcast(rate.strong(), info.level, SF);
    const size_t frame = x.size() / SF;
    x.erase(x.begin(), x.begin() + (long)(frame / 3));   // tuned in inside a superframe
    x.insert(x.end(), frame / 4, 0.f);
    const double rms = ofdmConfigFor(p).outRms, snr = info.neededCnDb + 2;
    kaalmtest::Rng rng(77);
    if (!fs) fs = p.sampleRate;
    if (fs != p.sampleRate) x = resampled(x, p.sampleRate, fs, 24000);
    KaalmReceiver rx(opened, fs);
    if (baseband) {
        feedBaseband(rx, x, p, cfoHz, snr, rng, fs);
    } else {
        kaalmtest::Watterson w;
        w.fs = fs;
        w.cfoHz = cfoHz;
        feed(rx, kaalmtest::applyChannel(x, w, snr, p.channelHz(), rng, rms * rms));
    }
    const KaalmStatus& st = rx.status();
    CHECK(rx.profile().level == info.level && rx.profile().id == p.id, "%d kbit/s, %s, %+.0f Hz, %s: found level %d", rate.kbps, info.name, cfoHz, baseband ? "baseband" : "audio", (int)rx.profile().level);
    CHECK(st.slots[0].superframesDecoded >= SF - 1 && st.slots[0].name == "Levels", "%d kbit/s, %s, %+.0f Hz, %s: %d superframes", rate.kbps, info.name, cfoHz, baseband ? "baseband" : "audio", (int)st.slots[0].superframesDecoded);
    if (baseband && p.preambleWord < 0) {   // counted from the old family's centre (test_kaalm_halfpilots), a carrier away at 4 kbit/s Weak
        auto bin = [](const BroadcastProfile& q) { const OfdmConfig c = ofdmConfigFor(q); return (double)std::llround(c.centerHz * c.fftSize / c.fs); };
        cfoHz += (bin(profileById(p.id)) - bin(p)) * 23.4375;
    }
    CHECK(std::fabs(st.cfoHz - cfoHz) < 3 && !st.newerFormat && !st.needsSampleRate, "%d kbit/s, %s, %+.0f Hz, %s: offset %.1f, newer %d", rate.kbps, info.name, cfoHz, baseband ? "baseband" : "audio", st.cfoHz, st.newerFormat);
}

void change(ProfileId id, ProtectionLevel first, ProtectionLevel second, ProtectionLevel third) {
    std::vector<float> x = broadcast(id, first, 3);
    for (ProtectionLevel l : {second, third}) { const std::vector<float> y = broadcast(id, l, 7); x.insert(x.end(), y.begin(), y.end()); }
    const size_t frame = x.size() / 17;
    KaalmReceiver rx(id);
    const struct { size_t end; ProtectionLevel level; } part[] = {{3, first}, {10, second}, {17, third}};
    size_t at = 0;
    for (const auto& q : part) {
        const uint64_t before = rx.status().slots[0].superframesDecoded;
        for (; at < q.end * frame; at += 4800) rx.feed(x.data() + at, std::min<size_t>(4800, x.size() - at));
        CHECK(rx.profile().level == q.level && rx.status().slots[0].superframesDecoded > before, "change to level %d: at %d, %d superframes", (int)q.level, (int)rx.profile().level, (int)(rx.status().slots[0].superframesDecoded - before));
    }
    rx.reset();
    CHECK(rx.profile().id == id, "reset: not the id it was opened with");
}

void laterVersion(const Rate& rate) {
    OfdmConfig c = ofdmConfigFor(profileWithLevel(rate.strong(), ProtectionLevel::Medium));
    for (int word : {0, 9, 3}) {
        if (word == 3 && rate.kbps != 32) continue;   // extra weak, which 32 kbit/s does not have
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
        KaalmReceiver rx(rate.strong());
        feed(rx, x);
        CHECK(rx.status().newerFormat && !rx.status().needsSampleRate && rx.status().slots[0].superframesDecoded == 0, "%d kbit/s, word %d: not said to be newer", rate.kbps, word);
    }
}

// A level of another bitrate with the same symbols is not our signal, and no newer format either.
void otherRate(const Rate& rate, const Rate& sent) {
    for (const LevelInfo& l : protectionLevels(sent.strong())) {
        KaalmReceiver rx(rate.strong());
        feed(rx, broadcast(sent.strong(), l.level, 4));
        CHECK(!rx.status().newerFormat && !rx.status().needsSampleRate && rx.status().slots[0].superframesDecoded == 0, "%d kbit/s receiver, %d kbit/s %s: newer %d", rate.kbps, sent.kbps, l.name, rx.status().newerFormat);
        // Strong and Weak have one seed for all bitrates, the old signals: their preamble is found, only the code fails. The new levels are never taken for one of ours.
        if (l.level != ProtectionLevel::Strong && l.level != ProtectionLevel::Weak)
            CHECK(rx.profile().level == ProtectionLevel::Standard, "%d kbit/s receiver, %d kbit/s %s: taken for level %d", rate.kbps, sent.kbps, l.name, (int)rx.profile().level);
    }
}

// Noise only: no signal, no newer format. The receiver's prefix gate keeps nearly all noise from the search, so the search itself gets windows of noise too.
void noiseOnly(const Rate& rate) {
    kaalmtest::Rng rng(71);
    KaalmReceiver rx(rate.strong());
    std::vector<float> x(4800);
    int newer = 0;
    for (int i = 0; i < 6000; i++) {   // 10 minutes
        for (float& v : x) v = 0.1f * (float)rng.gauss();
        rx.feed(x.data(), x.size());
        newer += rx.status().newerFormat || rx.status().needsSampleRate;
    }
    CHECK(newer == 0 && rx.status().slots[0].superframesDecoded == 0 && rx.profile().level == ProtectionLevel::Standard, "%d kbit/s, noise: newer %d, level %d", rate.kbps, newer, (int)rx.profile().level);

    std::vector<OfdmReceiver> levels;
    std::vector<const OfdmReceiver*> others;
    for (const LevelInfo& l : protectionLevels(rate.strong())) levels.emplace_back(ofdmConfigFor(profileWithLevel(rate.strong(), l.level)));
    for (const OfdmReceiver& r : levels) others.push_back(&r);
    const OfdmReceiver first(ofdmConfigFor(profileById(rate.strong())));
    std::vector<std::complex<float>> z((size_t)(first.layout().frameSamples() + 3 * first.layout().symbolLen()));
    float unknown = 0, known = 0;
    int sure = 0;
    for (int t = 0; t < 150; t++) {
        for (auto& v : z) { const float re = (float)rng.gauss(); v = {re, (float)rng.gauss()}; }
        const OfdmSearch f = first.search(z, t & 1, others);
        if (f.unknown.found) { unknown = std::max(unknown, f.unknown.rank); sure += f.unknown.rank >= 4.5f; }
        for (size_t i = 1; i < f.acq.size(); i++) if (f.acq[i].found) known = std::max(known, f.acq[i].rank);
    }
    // The long core of 32 kbit/s is tried at more places, and about 1 noise window in 5000 reaches 4.5 for a later version. One alone says nothing: the receiver
    // wants a second one a whole number of frames later.
    CHECK((rate.kbps == 32 ? sure <= 1 : unknown < 4.4f) && known < 4.4f, "%d kbit/s, noise: a match of rank %.2f for a later version, %.2f for a level; 4.5 is a sure one", rate.kbps, unknown, known);
}

// A station of another level right beside the one tuned to (edges 200 Hz apart, so inside the offsets the search allows), equally strong and with its preamble first:
// the receiver takes the station it is tuned to.
// 33 shared carriers are too few to find ExtraWeak by: it is searched over all its carriers, and every search finds it, also 1 dB under what the code needs.
void faintShortCore() {
    const ProfileId id = widthProfileId(1, 5, SignalVariant::Strong);   // 4 kbit/s
    std::vector<OfdmReceiver> levels;
    std::vector<const OfdmReceiver*> others;
    for (const LevelInfo& l : protectionLevels(id)) levels.emplace_back(ofdmConfigFor(profileWithLevel(id, l.level)));
    for (const OfdmReceiver& r : levels) others.push_back(&r);
    const OfdmReceiver first(ofdmConfigFor(profileById(id)));
    const LevelInfo info = protectionLevels(id).back();
    const OfdmConfig c = ofdmConfigFor(profileWithLevel(id, info.level));
    const std::vector<float> x = broadcast(id, info.level, 4);
    const size_t F = x.size() / 4, W = (size_t)(first.layout().frameSamples() + 3 * first.layout().symbolLen());
    const int N = 40;
    int right = 0;
    for (int t = 0; t < N; t++) {
        kaalmtest::Rng rng(300 + t);
        kaalmtest::Watterson w;
        const std::vector<float> y = kaalmtest::applyChannel(std::vector<float>(x.begin() + (long)(F + F * t / N), x.begin() + (long)(F + F * t / N + W)), w, info.neededCnDb - 1, info.widthHz, rng, c.outRms * c.outRms);
        const OfdmSearch f = first.search(analyticSignal(y.data(), y.size()), false, others);
        right += f.acq.back().found && f.acq.back().rank >= 4.5f && std::fabs(f.acq.back().cfoHz) < 3;
    }
    CHECK(right == N, "4 kbit/s, extra weak, faint: found in %d of %d searches", right, N);
}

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

int main(int argc, char** argv) {
    const int only = argc > 1 ? atoi(argv[1]) : 0;   // one bitrate
    noLevels();
    for (const Rate& rate : kRates) {
        if (only && rate.kbps != only) continue;
        format(rate);
        sameSignal(rate.strong(), ProtectionLevel::Strong);
        sameSignal(rate.weak(), ProtectionLevel::Weak);
        for (const LevelInfo& l : protectionLevels(rate.strong())) {
            decodes(rate, l);
            blind(rate, l, rate.strong(), 1210, false);
            blind(rate, l, rate.weak(), -2300, true);
            blind(rate, l, rate.strong(), 4700, true);
            if (rate.kbps != 32) continue;
            blind(rate, l, rate.weak(), 1210, false, 96000);   // the same in a receiver with faster sampling
            blind(rate, l, rate.strong(), -2300, true, 96000);
        }
        laterVersion(rate);
        if (rate.kbps == 32) change(rate.strong(), ProtectionLevel::Strong, ProtectionLevel::Medium, ProtectionLevel::ExtraStrong);
        if (rate.kbps != 16) noiseOnly(rate);   // 16 and 32 kbit/s have the same length of core
        for (const Rate& sent : kRates) if (sent.index != rate.index && (rate.kbps < 16) == (sent.kbps < 16)) otherRate(rate, sent);   // 16 and 32 kbit/s have other symbols than 4 and 8
    }
    if (!only || only == 4) faintShortCore();
    if (only && only != 16) return g_fail ? 1 : 0;
    change(kStrong16, ProtectionLevel::Strong, ProtectionLevel::ExtraWeak, ProtectionLevel::Weak);
    change(kStrong16, ProtectionLevel::Strong, ProtectionLevel::StrongRings, ProtectionLevel::Strong);   // the same width: only the preamble tells them apart
    beside(ProtectionLevel::StrongRings, ProtectionLevel::Strong);
    beside(ProtectionLevel::Strong, ProtectionLevel::StrongRings);
    beside(ProtectionLevel::ExtraStrong, ProtectionLevel::Strong);
    beside(ProtectionLevel::ExtraStrong, ProtectionLevel::Weak);
    beside(ProtectionLevel::Strong, ProtectionLevel::Weak);
    printf(g_fail ? "FAILED (%d)\n" : "ok\n", g_fail);
    return g_fail ? 1 : 0;
}
