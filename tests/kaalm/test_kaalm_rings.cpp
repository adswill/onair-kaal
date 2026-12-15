// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The strong signal with its 64 points on four rings (ProtectionLevel::StrongRings; ofdm.h: ringMap; docs/KAALM-RINGS.md).
//  - the points: four rings of 16, unit power, Gray labels round the ring; soft bits and the nearest point agree with them
//  - the order of the coded bits is part of the signal format
//  - the outer ring only moves outward when the peaks are lowered
//  - in noise it decodes where the uneven square levels do not yet
// Finding and receiving it without being told is in test_kaalm_levels, with the other levels.
#include "dect2/kaalm/multilevel.h"
#include "dect2/kaalm/profile.h"
#include "hf_channel.h"
#include <bit>
#include <cmath>
#include <cstdio>
#include <vector>

using namespace dect2::kaalm;
static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); g_fail++; } } while (0)

namespace {
cf point(int lab) {
    uint8_t b[6];
    for (int i = 0; i < 6; i++) b[i] = (uint8_t)((lab >> (5 - i)) & 1);
    return ringMap(b);
}

void points() {
    double power = 0;
    int on[4] = {};
    for (int lab = 0; lab < 64; lab++) {
        const cf x = point(lab);
        power += std::norm(x) / 64;
        for (int r = 0; r < 4; r++) on[r] += std::fabs(std::abs(x) - kRingRadii[r]) < 1e-4f;
        CHECK(std::abs(ringNearest(x * 1.02f) - x) < 1e-6f, "label %d: another point is nearer", lab);
        float l[6];
        for (const cf d : {cf(0.03f, -0.03f), cf(-0.03f, 0.03f)}) {
            ringDemap(x + d, 0.1f, l);
            for (int i = 0; i < 6; i++) CHECK((l[i] < 0) == (((lab >> (5 - i)) & 1) == 1), "label %d bit %d soft value %.2f", lab, i, l[i]);
        }
        // the next point round the ring differs in one label bit
        int next = -1;
        double least = 10;
        for (int o = 0; o < 64; o++) {
            if ((o & 3) != (lab & 3) || o == lab) continue;
            const double turn = std::arg(point(o) * std::conj(x));
            if (turn > 0 && turn < least) { least = turn; next = o; }
        }
        CHECK(next >= 0 && std::popcount((unsigned)(next ^ lab)) == 1, "labels %d and %d are neighbours", lab, next);
    }
    CHECK(std::fabs(power - 1) < 1e-3, "mean power %.5f", power);
    for (int r = 0; r < 4; r++) CHECK(on[r] == 16, "%d points on ring %d", on[r], r);
}

BroadcastProfile strong16(bool rings) { return profileWithLevel(widthProfileId(1, 3, SignalVariant::Strong), rings ? ProtectionLevel::StrongRings : ProtectionLevel::Strong); }

struct Frame { std::vector<uint8_t> info, bits; };
Frame makeFrame(const BroadcastProfile& p, const MultilevelMapper& m, size_t bits, uint64_t seed) {
    kaalmtest::Rng r(seed);
    Frame f;
    f.info.resize(computeBudget(p).slots[0].infoBytes);
    for (auto& v : f.info) v = (uint8_t)(r.next() >> 24);
    f.bits.assign(bits, 0);
    m.encode({f.info}, f.bits);
    return f;
}

void format() {
    const BroadcastProfile p = strong16(true), q = strong16(false);
    CHECK(p.rings64 && !p.shaped64 && q.shaped64 && !q.rings64, "which points");
    CHECK(p.numCarriers == q.numCarriers && computeBudget(p).slots[0].infoBytes == computeBudget(q).slots[0].infoBytes, "not the width and the payload of Strong");
    const MultilevelMapper m(p, 0);
    const Frame f = makeFrame(p, m, OfdmLayout(ofdmConfigFor(p)).bitsPerFrame(), 5);
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint8_t b : f.bits) { h ^= b; h *= 0x100000001b3ull; }
    CHECK(h == 0x21f7f759d3f3dfd9ull, "the bits of a frame changed: 0x%016llx", (unsigned long long)h);
}

// What was sent, read from the symbols without noise: only points of the outer ring may be off their place, and only outward.
void peaks() {
    OfdmConfig c = ofdmConfigFor(strong16(true));
    c.clipRatioDb = 0;   // the moves alone
    const OfdmModulator mod(c);
    const OfdmReceiver rx(c);
    const MultilevelMapper m(strong16(true), 0);
    const Frame f = makeFrame(strong16(true), m, mod.layout().bitsPerFrame(), 9);
    std::vector<float> x = mod.modulateFrame(f.bits);
    x.insert(x.begin(), 4096, 0.f);
    x.insert(x.end(), 4096, 0.f);
    const OfdmFrame fr = rx.demodulateFrame(analyticSignal(x.data(), x.size()), 4096, 0);
    int moved = 0, wrong = 0;
    for (size_t j = 0; j < fr.eqCells.size(); j++) {
        const cf want = ringMap(&f.bits[mod.layout().cellBit0(j)]), e = fr.eqCells[j] / want;   // 1: in place; more: outward
        const bool outer = std::abs(want) > 1.4f;
        if (outer && e.real() > 1.03f) moved++;
        if (std::fabs(e.imag()) * std::abs(want) > 0.06f || (e.real() - 1) * std::abs(want) < -0.06f || (!outer && (e.real() - 1) * std::abs(want) > 0.06f)) wrong++;
    }
    CHECK(moved > 20 && wrong == 0, "%d outer points moved outward, %d of %zu off their place", moved, wrong, fr.eqCells.size());
}

int decoded(bool rings, double snrDb, int N) {
    const BroadcastProfile p = strong16(rings);
    const OfdmConfig c = ofdmConfigFor(p);
    const OfdmModulator mod(c);
    const OfdmReceiver rx(c);
    const MultilevelMapper m(p, 0);
    const int pad = 4096;
    int good = 0;
    for (int t = 0; t < N; t++) {
        const Frame f = makeFrame(p, m, mod.layout().bitsPerFrame(), 100 + (uint64_t)t);
        std::vector<float> y = mod.modulateFrame(f.bits);
        y.insert(y.begin(), (size_t)pad, 0.f);
        y.insert(y.end(), (size_t)pad, 0.f);
        kaalmtest::Watterson w;
        w.fs = c.fs;
        kaalmtest::Rng r(900 + (uint64_t)t);
        y = kaalmtest::applyChannel(y, w, snrDb, p.channelHz(), r, (double)c.outRms * c.outRms);
        const OfdmFrame fr = rx.demodulateFrame(analyticSignal(y.data(), y.size()), pad, 0);
        const auto d = m.decodeLevel(0, m.levelLlrFromFrame(0, fr.llr));
        good += d.allOk() && d.infoBytes == f.info;
    }
    return good;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc > 1) {   // by hand: frames decoded of 100 at each C/N
        for (double s = 14.9; s < 15.65; s += 0.1) printf("%.1f dB: rings %d, uneven levels %d\n", s, decoded(true, s, 100), decoded(false, s, 100));
        return 0;
    }
    points();
    format();
    peaks();
    const int N = 100, r = decoded(true, 15.25, N), u = decoded(false, 15.25, N);
    printf("16 kbit/s, strong signal at 15.25 dB: rings %d, uneven levels %d of %d frames\n", r, u, N);
    CHECK(r >= u + 10, "rings %d, uneven levels %d", r, u);
    printf(g_fail ? "FAILED (%d)\n" : "ok\n", g_fail);
    return g_fail ? 1 : 0;
}
