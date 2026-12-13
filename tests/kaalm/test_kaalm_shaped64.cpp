// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The strong code family's 64-QAM signals use uneven levels and their own order of the coded bits (profile.h: shaped64; ofdm.h: kShapedLevels).
//  - which profiles do: the strong family's with one code of rate 17/24 up; not the layered ones, not the first family
//  - the levels, their labels, and that the soft bits, the decided points and the sent cells agree on them
//  - the order of the coded bits is part of the signal format
//  - 16 kbit/s strong signal decodes at a level where the square grid does not
#include "dect2/kaalm/multilevel.h"
#include "dect2/kaalm/profile.h"
#include "hf_channel.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>
#include <vector>

using namespace dect2::kaalm;
static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); g_fail++; } } while (0)

namespace {
void whichProfiles() {
    int shaped = 0;
    for (ProfileId id : allProfiles()) {
        CHECK(!profileById(id).shaped64 && !ofdmConfigFor(profileById(id)).shaped64, "%s: first family", profileById(id).name);
        if (!familyAvailable(profileById(id), CodeFamily::Strong)) continue;
        const BroadcastProfile p = profileWithFamily(id, CodeFamily::Strong);
        const bool want = p.numLevels == 1 && p.bitsPerCell() == 6 && p.levels[0].kb >= 17;
        CHECK(p.shaped64 == want && ofdmConfigFor(p).shaped64 == want, "%s: strong family", p.name);
        shaped += want;
    }
    CHECK(shaped > 0, "no profile uses the uneven levels");
}

void levels() {
    const float want[8] = {-1.14396f, -0.71492f, -0.14145f, -0.40031f, 1.14396f, 0.71492f, 0.14145f, 0.40031f};   // by label, Gray
    double power = 0;
    for (int lab = 0; lab < 64; lab++) {
        uint8_t b[6];
        for (int i = 0; i < 6; i++) b[i] = (uint8_t)((lab >> (5 - i)) & 1);
        const cf x = qamMap(b, 6, true);
        CHECK(std::fabs(x.real() - want[lab >> 3]) < 1e-6f && std::fabs(x.imag() - want[lab & 7]) < 1e-6f, "label %d at %.5f %.5f", lab, x.real(), x.imag());
        power += std::norm(x) / 64;
        // the nearest point of a moved one (less than half the closest spacing) is the same: every soft bit keeps its sign
        for (const cf d : {cf(0.12f, -0.12f), cf(-0.12f, 0.12f)}) {
            float l[6];
            qamDemap(x + d, 0.1f, 6, l, true);
            for (int i = 0; i < 6; i++) CHECK((l[i] < 0) == (b[i] == 1), "label %d bit %d soft value %.2f", lab, i, l[i]);
        }
    }
    CHECK(std::fabs(power - 1) < 1e-4, "mean power %.5f", power);
}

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

void bitOrder(const BroadcastProfile& p) {
    const OfdmLayout lay(ofdmConfigFor(p));
    const MultilevelMapper m(p, 0);
    const Frame f = makeFrame(p, m, lay.bitsPerFrame(), 5);
    // the soft bits' way back: the frame bits of a second message differ from the first one's exactly where the codewords do
    const Frame g = makeFrame(p, m, lay.bitsPerFrame(), 6);
    std::vector<float> diff(f.bits.size());
    for (size_t i = 0; i < diff.size(); i++) diff[i] = f.bits[i] != g.bits[i] ? -1.f : 1.f;
    const std::vector<float> a = m.levelLlrFromFrame(0, diff), zero = m.levelLlrFromFrame(0, std::vector<float>(diff.size(), 1.f));
    const std::vector<uint8_t> cf1 = m.levelBits(0, f.info), cg = m.levelBits(0, g.info);
    const LevelPlan& lp = m.levels()[0];
    size_t wrong = 0;
    for (size_t i = 0; i < a.size(); i++) wrong += (a[i] != zero[i]) != (cf1[i] != cg[i]);
    CHECK(wrong == 0, "%zu coded bits come back in another place", wrong);
    // block column k of every codeword: its bits all sit on one label bit
    const char* columns = "013440532341540301152252";
    for (int k = 0; k < 24; k++) {
        std::set<int> at;
        for (size_t j = 0; j < diff.size(); j++) {
            if (j % 997 != (size_t)k) continue;   // a sample of the positions
            std::vector<float> one(diff.size(), 1.f);
            one[j] = -1.f;
            const std::vector<float> o = m.levelLlrFromFrame(0, one);
            for (size_t i = 0; i < (size_t)lp.n * lp.codewords; i++)
                if (o[i] != zero[i]) CHECK((int)(j % 6) == columns[i % lp.n / lp.Z] - '0', "codeword bit %zu (column %zu) on label bit %zu", i, i % lp.n / lp.Z, j % 6);
        }
    }
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint8_t b : f.bits) { h ^= b; h *= 0x100000001b3ull; }
    CHECK(h == 0x802a9be9034b31a7ull, "the bits of a frame changed: 0x%016llx", (unsigned long long)h);
}

void sensitivity(const BroadcastProfile& p) {
    const OfdmConfig c = ofdmConfigFor(p);
    const OfdmModulator mod(c);
    const OfdmReceiver rx(c);
    const MultilevelMapper m(p, 0);
    const int N = 20, pad = 4096;
    int good = 0;
    for (int t = 0; t < N; t++) {
        const Frame f = makeFrame(p, m, mod.layout().bitsPerFrame(), 100 + (uint64_t)t);
        const std::vector<float> x = mod.modulateFrame(f.bits);
        std::vector<float> y((size_t)pad, 0.f);
        y.insert(y.end(), x.begin(), x.end());
        y.insert(y.end(), (size_t)pad, 0.f);
        kaalmtest::Watterson w;
        w.fs = c.fs;
        kaalmtest::Rng r(900 + (uint64_t)t);
        y = kaalmtest::applyChannel(y, w, 15.8, p.channelHz(), r, (double)c.outRms * c.outRms);
        const OfdmFrame fr = rx.demodulateFrame(analyticSignal(y.data(), y.size()), pad, 0);
        const auto d = m.decodeLevel(0, m.levelLlrFromFrame(0, fr.llr));
        good += d.allOk() && d.infoBytes == f.info;
    }
    printf("%s: %d of %d frames at 15.8 dB\n", p.name, good, N);
    CHECK(good >= N * 3 / 4, "only %d of %d frames", good, N);
}
}  // namespace

int main() {
    const BroadcastProfile p = profileWithFamily(widthProfileId(1, 3, SignalVariant::Strong), CodeFamily::Strong);
    whichProfiles();
    levels();
    bitOrder(p);
    sensitivity(p);
    printf(g_fail ? "FAILED (%d)\n" : "ok\n", g_fail);
    return g_fail ? 1 : 0;
}
