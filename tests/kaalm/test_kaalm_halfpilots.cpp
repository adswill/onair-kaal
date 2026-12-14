// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The strong code family's signals have a pilot on every 32nd carrier of a symbol, the first family's on every 8th (16th from 32 kbit/s up), and are narrower for
// the same payload (profile.h: profileWithFamily).
//  - their widths are part of the signal format; payload, centre and sample rate are the first family's
//  - they decode end to end with a carrier offset, one station and three, real and complex input
//  - the first family's cells, pilots and preamble are the ones of the code before the change, and its signal still decodes
#include "dect2/kaalm/generator.h"
#include "dect2/kaalm/receiver.h"
#include "hf_channel.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

using namespace dect2::kaalm;
static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); g_fail++; } } while (0)

namespace {
struct Row { int rate, carriers[2], sparse[2]; };   // rate index; {strong, weak} signal
const Row kRows[] = {{3, {219, 489}, {197, 440}}, {4, {109, 207}, {98, 187}}, {5, {53, 99}, {47, 89}}};
// One station of every rate index, {strong, weak} signal, strong family.
const int kOne[kNumWidthRates][2] = {{817, 2447}, {386, 742}, {283, 544}, {197, 440}, {98, 187}, {47, 89}, {26, 48}, {16, 28}, {1421, 2736}, {2108, 4068}, {2796, 5395}};

// Every data cell, pilot and preamble value of the first family's 4, 8 and 16 kbit/s layouts, 1 to 8 stations (FNV-1a).
constexpr uint64_t kFirstLayouts = 0x599bb6e4e064beefull;
uint64_t firstLayouts() {
    uint64_t h = 0xcbf29ce484222325ull;
    auto add = [&](int v) { for (int i = 0; i < 4; i++) { h ^= (uint8_t)((unsigned)v >> (8 * i)); h *= 0x100000001b3ull; } };
    for (const Row& r : kRows)
        for (int v = 0; v < 2; v++)
            for (int n = 1; n <= kMaxVariantStations; n++) {
                const OfdmConfig c = ofdmConfigFor(profileById(widthProfileId(n, r.rate, (SignalVariant)v)));
                const OfdmLayout l(c);
                for (int x : {c.numCarriers, c.pilotDx, c.pilotDy, c.nSymbols, c.cpLen, c.fftSize, l.firstBin(), (int)c.seed}) add(x);
                for (const auto& cell : l.cells()) { add(cell.sym); add(cell.car); }
                for (int k = 0; k < c.numCarriers; k++) {
                    add(l.preambleValue(k).real() > 0);
                    for (int s = 0; s < c.nSymbols; s++) if (l.isPilot(s, k)) add(l.pilotValue(s, k).real() > 0 ? 1 : 2);
                }
            }
    return h;
}

// Whether this many carriers hold the control block, the audio and the rate's pictures for every station.
bool carries(BroadcastProfile p, int carriers) {
    p.numCarriers = carriers;
    const std::vector<uint8_t> so = slotOfCells(OfdmLayout::countDataCells(ofdmConfigFor(p)), p.slots);
    for (int s = 0; s < p.slots; s++) {
        SlotBudget b;
        b.slot = s;
        b.cells = (size_t)std::count(so.begin(), so.end(), (uint8_t)s);
        b.levels = levelPlans(p, b.cells);
        for (const LevelPlan& l : b.levels) b.infoBytes += l.infoBytes;
        const SlotPayloadLayout l = slotPayloadLayout(p, b);
        if (!l.strict || l.pictureBytes < (size_t)p.pictureRecordsPerSlot() * kPictureRecordBytes) return false;
    }
    return true;
}

// Every rate, signal and number of stations: the same code, centre and sample rate as the first family, and the fewest carriers that hold the payload.
void fewest() {
    for (int ri = 0; ri < kNumWidthRates; ri++)
        for (int v = 0; v < 2; v++)
            for (int n = 1; n <= maxStationsForRate(ri); n++) {
                const ProfileId id = widthProfileId(n, ri, (SignalVariant)v);
                const BroadcastProfile a = profileById(id), b = profileWithFamily(id, CodeFamily::Strong);
                CHECK(b.pilotDx == 32 && b.pilotDy == 4 && (n > 1 || b.numCarriers == kOne[ri][v]), "%s: %d carriers, pilots every %d", b.name, b.numCarriers, b.pilotDx);
                CHECK(b.sampleRate == a.sampleRate && b.levels[0].kb == a.levels[0].kb && b.levels[0].axisBits == a.levels[0].axisBits, "%s: rate or code", b.name);
                CHECK(std::fabs(ofdmConfigFor(a).centerHz - ofdmConfigFor(b).centerHz) < 12, "%s: centre", b.name);
                CHECK(carries(b, b.numCarriers), "%s: the payload does not fit %d carriers", b.name, b.numCarriers);
                CHECK(b.numCarriers == 16 || !carries(b, b.numCarriers - 1), "%s: the payload fits fewer than %d carriers", b.name, b.numCarriers);   // 16: the least there may be
            }
}

void format() {
    for (const Row& r : kRows)
        for (int v = 0; v < 2; v++)
            for (int n = 1; n <= kMaxVariantStations; n++) {
                const ProfileId id = widthProfileId(n, r.rate, (SignalVariant)v);
                const BroadcastProfile a = profileById(id), b = profileWithFamily(id, CodeFamily::Strong);
                CHECK(a.numCarriers == r.carriers[v] * n && a.pilotDx == 8 && a.firstCarrier == 13, "%s: first family %d carriers, pilots every %d", a.name, a.numCarriers, a.pilotDx);
                CHECK((n > 1 || b.numCarriers == r.sparse[v]) && b.pilotDx == 32 && b.pilotDy == a.pilotDy, "%s: strong family %d carriers, pilots every %d", b.name, b.numCarriers, b.pilotDx);
                CHECK(b.sampleRate == a.sampleRate && b.levels[0].kb == a.levels[0].kb && b.levels[0].axisBits == a.levels[0].axisBits, "%s: rate or code", b.name);
                const OfdmConfig ca = ofdmConfigFor(a), cb = ofdmConfigFor(b);
                CHECK(std::fabs(ca.centerHz - cb.centerHz) < 12, "%s: centre %.1f and %.1f Hz", a.name, ca.centerHz, cb.centerHz);
                const ProfileBudget ba = computeBudget(a), bb = computeBudget(b);
                for (int s = 0; s < n; s++) {
                    const SlotPayloadLayout la = slotPayloadLayout(a, ba.slots[(size_t)s]), lb = slotPayloadLayout(b, bb.slots[(size_t)s]);
                    CHECK(lb.fits && lb.strict && lb.audioBytes == la.audioBytes && lb.pictureBytes == la.pictureBytes, "%s station %d: audio %zu and %zu, pictures %zu and %zu bytes", a.name, s,
                          la.audioBytes, lb.audioBytes, la.pictureBytes, lb.pictureBytes);
                }
            }
}

void endToEnd(ProfileId id, CodeFamily family, double snrDb, double cfoHz, bool baseband) {
    const int SF = 5;
    Generator g;
    g.setProfile(id, family);
    const BroadcastProfile& p = g.profile();
    for (int s = 0; s < p.slots; s++) {
        SlotInput in;
        in.channels = p.stereo ? 2 : 1;
        in.pcm.resize((size_t)(p.superframeSeconds() * SF * 48000) * (size_t)in.channels);
        for (size_t i = 0; i < in.pcm.size(); i++) in.pcm[i] = 0.2f * (float)std::sin(2 * M_PI * 330 * (double)(i / (size_t)in.channels) / 48000.0);
        in.name = "Half pilots"; in.callsign = "ABC12" + std::to_string(s);
        g.setSlot(s, in);
    }
    std::vector<float> x = g.render();
    const size_t frame = x.size() / SF;
    x.insert(x.begin(), 4000, 0.f);
    x.insert(x.end(), frame, 0.f);
    kaalmtest::Watterson w;
    w.fs = p.sampleRate; w.cfoHz = baseband ? 0 : cfoHz;   // a negative offset would fold a real signal at DC: the complex one is moved below
    kaalmtest::Rng rng((uint64_t)id);
    const double rms = ofdmConfigFor(p).outRms;
    x = kaalmtest::applyChannel(x, w, snrDb, p.channelHz(), rng, rms * rms);
    KaalmReceiver rx(id);
    if (baseband) {   // a radio tuned to the centre of the first family's signal
        const OfdmConfig c = ofdmConfigFor(profileById(id));
        std::vector<cf> z = analyticSignal(x.data(), x.size());
        const double m = (double)std::llround(c.centerHz * c.fftSize / c.fs) / c.fftSize - cfoHz / c.fs;
        for (size_t i = 0; i < z.size(); i++) z[i] *= std::polar(1.f, (float)(-2 * M_PI * std::fmod(m * (double)i, 1.0)));
        for (size_t i = 0; i < z.size(); i += 4800) rx.feedBaseband(z.data() + i, std::min<size_t>(4800, z.size() - i));
    } else {
        for (size_t i = 0; i < x.size(); i += 4800) rx.feed(x.data() + i, std::min<size_t>(4800, x.size() - i));
    }
    const KaalmSlotStatus& s = rx.status().slots[0];
    CHECK(rx.profile().family == family && rx.profile().numCarriers == p.numCarriers, "%s: received as the other family", p.name);
    CHECK(std::fabs(rx.status().cfoHz - cfoHz) < 3, "%s: offset %.1f Hz, found %.1f", p.name, cfoHz, rx.status().cfoHz);
    const std::vector<float> au = rx.takeAudio(0);
    double e = 0;
    for (float v : au) e += (double)v * v;
    CHECK(s.superframesFull >= (uint64_t)SF - 1 && s.name == "Half pilots" && s.audioLayersOk == p.audioLayers && e > 1, "%s: %llu of %d superframes, %d layers, audio %.1f", p.name,
          (unsigned long long)s.superframesFull, SF, s.audioLayersOk, e);
    printf("%-28s %s family, %4d carriers, %4.1f dB, %5.0f Hz off, %s: %llu/%d\n", p.name, family == CodeFamily::Strong ? "strong" : "first", p.numCarriers, snrDb, cfoHz, baseband ? "complex" : "real",
           (unsigned long long)s.superframesFull, SF);
}
}  // namespace

int main() {
    fewest();
    format();
    const uint64_t h = firstLayouts();
    CHECK(h == kFirstLayouts, "the first family's layouts changed: 0x%016llx", (unsigned long long)h);
    for (const Row& r : kRows)
        for (int v = 0; v < 2; v++) {
            const double snr = v ? 14 : 22;
            for (CodeFamily f : {CodeFamily::Strong, CodeFamily::First}) {
                endToEnd(widthProfileId(1, r.rate, (SignalVariant)v), f, snr, 0, false);
                endToEnd(widthProfileId(1, r.rate, (SignalVariant)v), f, snr, -700, true);
            }
            endToEnd(widthProfileId(3, r.rate, (SignalVariant)v), CodeFamily::Strong, snr, 400, false);
        }
    printf(g_fail ? "FAILED (%d)\n" : "ok\n", g_fail);
    return g_fail ? 1 : 0;
}
