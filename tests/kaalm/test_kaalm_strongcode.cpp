// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KAAL-M code families. First family: codewords, slot bits and decoder decisions are pinned to hashes made with the code before the strong family
// existed (07cc175). Strong family: codewords pinned (they are part of the signal format), zero syndrome against a matrix check of this file's own,
// no 4-cycles at any size a profile uses, no words of few bits in the rates of the weak signals, round trips through noise, and decodeFast against decode.
// KAALM_STRONG_MEASURE=1 measures both families in noise (QPSK): SNR at 5 % codeword failure and decode time per information bit; =2 the SNR of
// every rate, with fewer trials.
#include "dect2/kaalm/ldpc_long.h"
#include "dect2/kaalm/multilevel.h"
#include "dect2/kaalm/profile.h"
#include "hf_channel.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <set>
#include <utility>
#include <vector>

using namespace dect2::kaalm;
static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); g_fail++; } } while (0)

namespace {
struct Hash {   // FNV-1a
    uint64_t h = 0xcbf29ce484222325ull;
    void add(const std::vector<uint8_t>& v) { for (uint8_t b : v) { h ^= b; h *= 0x100000001b3ull; } }
    void add(int v) { for (int i = 0; i < 4; i++) { h ^= (uint8_t)((unsigned)v >> (8 * i)); h *= 0x100000001b3ull; } }
};

std::vector<uint8_t> randomBits(int n, kaalmtest::Rng& r) {
    std::vector<uint8_t> v((size_t)n);
    for (auto& b : v) b = (uint8_t)((r.next() >> 20) & 1);
    return v;
}
// soft bits with integer-made noise (no libm: the same on every machine), uniform in +-spread around +-4
std::vector<float> roughLlr(const std::vector<uint8_t>& bits, int spread, kaalmtest::Rng& r) {
    std::vector<float> l(bits.size());
    for (size_t i = 0; i < l.size(); i++) l[i] = (bits[i] ? -4.f : 4.f) + (float)((int)((r.next() >> 16) % (uint64_t)(2 * spread * 64 + 1)) - spread * 64) / 64.f;
    return l;
}
std::vector<float> awgnLlr(const std::vector<uint8_t>& bits, double esn0Db, kaalmtest::Rng& r) {   // QPSK: each bit has half the symbol's energy
    const double s2 = std::pow(10, -esn0Db / 10);   // noise variance per axis over the axis energy
    std::vector<float> l(bits.size());
    for (size_t i = 0; i < l.size(); i++) l[i] = (float)(2 / s2 * ((bits[i] ? -1 : 1) + std::sqrt(s2) * r.gauss()));
    return l;
}

#ifndef STRONGCODE_HASH_TOOL
constexpr uint64_t kFirstCodewords = 0x19c89b4da04e8e74ull, kFirstSlots = 0xb0e80e077b09dec9ull, kFirstDecisions = 0x2c2a457402aa64abull;
constexpr uint64_t kStrongCodewords = 0x8bd55d2e00977e67ull;
#endif

uint64_t firstCodewords() {
    Hash h;
    for (int kb = 1; kb <= 21; kb++)
        for (int Z : {32, 61, 96, 128})
            for (uint32_t seed : {1u, 0xC0FFEEu, 0xC0FFEFu, 0xC0FFF0u}) {
                const LdpcLong c(kb, Z, seed);
                kaalmtest::Rng r((uint64_t)(kb * 1000 + Z));
                std::vector<uint8_t> cw((size_t)c.n());
                c.encode(randomBits(c.k(), r).data(), cw.data());
                h.add(cw);
            }
    return h.h;
}

// every profile: the plan of every slot, the bits put into the frame, and what decodeLevel makes of noisy soft bits
void firstMappers(uint64_t* slots, uint64_t* decisions) {
    Hash hs, hd;
    for (ProfileId id : allProfiles()) {
        const BroadcastProfile& p = profileById(id);
        const ProfileBudget b = computeBudget(p);
        const MultilevelMapper m(p, 0);
        kaalmtest::Rng r((uint64_t)id + 5);
        std::vector<std::vector<uint8_t>> info;
        for (const LevelPlan& lp : m.levels()) {
            hs.add(lp.kb); hs.add(lp.Z); hs.add(lp.codewords); hs.add((int)lp.infoBytes);
            std::vector<uint8_t> v(lp.infoBytes);
            for (auto& x : v) x = (uint8_t)(r.next() >> 24);
            info.push_back(v);
        }
        std::vector<uint8_t> frame(b.dataCells * (size_t)p.bitsPerCell(), 0);
        m.encode(info, frame);
        hs.add(frame);
        const std::vector<uint8_t> lvl = m.levelBits(0, info[0]);
        for (int spread : {6, 9}) {
            const MultilevelMapper::LevelDecode d = m.decodeLevel(0, roughLlr(lvl, spread, r));
            hd.add(d.codewordsOk); hd.add(d.hardBits);
        }
    }
    *slots = hs.h;
    *decisions = hd.h;
}
}  // namespace

#ifdef STRONGCODE_HASH_TOOL   // built by hand against the old sources to make the constants
int main() {
    uint64_t s, d;
    firstMappers(&s, &d);
    printf("first 0x%016llxull 0x%016llxull 0x%016llxull\n", (unsigned long long)firstCodewords(), (unsigned long long)s, (unsigned long long)d);
}
#else
namespace {
void testFirstUnchanged() {
    uint64_t s, d;
    firstMappers(&s, &d);
    const uint64_t c = firstCodewords();
    CHECK(c == kFirstCodewords, "first family codewords changed: 0x%016llx", (unsigned long long)c);
    CHECK(s == kFirstSlots, "first family slot bits changed: 0x%016llx", (unsigned long long)s);
    CHECK(d == kFirstDecisions, "first family decoder decisions changed: 0x%016llx", (unsigned long long)d);
}

// (kb, Z) of every level of every profile sent with the strong family
std::set<std::pair<int, int>> sizesInUse(int* noCode) {
    std::set<std::pair<int, int>> v;
    auto add = [&](BroadcastProfile p) {
        if (familyAvailable(p, CodeFamily::Strong)) p = profileWithFamily(p.id, CodeFamily::Strong); else p.family = CodeFamily::Strong;
        for (const SlotBudget& sb : computeBudget(p).slots)
            for (const LevelPlan& lp : sb.levels) {
                CHECK(lp.n <= maxCodewordBits(CodeFamily::Strong) && (size_t)lp.codewords * lp.n + lp.fillerBits == lp.bitsAvail, "%s: level plan", p.name);
                if (lp.kb < kStrongMinKb || lp.kb > kStrongMaxKb) { (*noCode)++; printf("no strong code: id %d %s kb %d\n", (int)p.id, p.name, lp.kb); continue; }
                v.insert({lp.kb, lp.Z});
            }
    };
    for (ProfileId id : allProfiles()) add(profileById(id));
    for (int n = 1; n <= kMaxStations; n++)
        for (int r = 0; r < kNumStationRates; r++) {
            BroadcastProfile p;
            if (multiSlotProfile(n, (StationRate)r, p)) add(p);
        }
    return v;
}

using Matrix = std::vector<std::vector<int>>;   // [block row][block column] shift, -1 = empty
Matrix matrixOf(const LdpcLong& c) {
    Matrix m((size_t)(24 - c.k() / c.Z()), std::vector<int>(24));
    for (size_t r = 0; r < m.size(); r++) for (int j = 0; j < 24; j++) m[r][(size_t)j] = c.shiftAt((int)r, j);
    return m;
}
bool zeroSyndrome(const Matrix& m, int Z, const std::vector<uint8_t>& cw) {
    for (const auto& row : m)
        for (int z = 0; z < Z; z++) {
            int s = 0;
            for (int j = 0; j < 24; j++) if (row[(size_t)j] >= 0) s ^= cw[(size_t)(j * Z + (z + row[(size_t)j]) % Z)];
            if (s) return false;
        }
    return true;
}

void testStrongStructure() {
    int noCode = 0;
    const auto sizes = sizesInUse(&noCode);
    int zmin = 1 << 30, zmax = 0;
    for (const auto& [kb, Z] : sizes) {
        const auto c = LdpcLong::strong(kb, Z);
        CHECK(c->n() == 24 * Z && c->k() == kb * Z && c->Z() == Z, "strong %d/%d sizes", kb, Z);
        const int f = c->fourCycles();
        CHECK(f == 0, "strong %d/24 Z %d: %d 4-cycles", kb, Z, f);
        const Matrix m = matrixOf(*c);
        for (int j = 0; j < kb; j++) {
            int deg = 0;
            for (const auto& row : m) deg += row[(size_t)j] >= 0;
            CHECK(deg >= 3, "strong %d/24 column %d has degree %d", kb, j, deg);
        }
        kaalmtest::Rng r((uint64_t)(kb * 1000 + Z));
        std::vector<uint8_t> cw((size_t)c->n());
        c->encode(randomBits(c->k(), r).data(), cw.data());
        CHECK(zeroSyndrome(m, Z, cw) && c->checkSyndrome(cw.data()), "strong %d/24 Z %d: syndrome", kb, Z);
        zmin = std::min(zmin, Z); zmax = std::max(zmax, Z);
    }
    printf("strong family: %zu sizes in use, Z %d..%d, %d levels without a code\n", sizes.size(), zmin, zmax, noCode);
    CHECK(!sizes.empty(), "no sizes");

    Hash h;
    for (int kb = kStrongMinKb; kb <= kStrongMaxKb; kb++)
        for (int Z : {64, 300, 512}) {
            const auto c = LdpcLong::strong(kb, Z);
            CHECK(c == LdpcLong::strong(kb, Z), "strong codes are shared");
            kaalmtest::Rng r((uint64_t)(kb * 1000 + Z));
            std::vector<uint8_t> cw((size_t)c->n());
            c->encode(randomBits(c->k(), r).data(), cw.data());
            h.add(cw);
            // the check notices a matrix with any one shift altered
            Matrix m = matrixOf(*c);
            CHECK(zeroSyndrome(m, Z, cw), "strong %d/24 Z %d: syndrome", kb, Z);
            for (auto& row : m)
                for (int& s : row)
                    if (s >= 0) {
                        const int was = s;
                        s = (s + 1) % Z;
                        CHECK(!zeroSyndrome(m, Z, cw), "strong %d/24 Z %d: an altered shift goes unnoticed", kb, Z);
                        s = was;
                    }
        }
    CHECK(h.h == kStrongCodewords, "strong family codewords changed: 0x%016llx", (unsigned long long)h.h);
    for (int kb : {kStrongMinKb - 1, kStrongMaxKb + 1}) {
        bool threw = false;
        try { LdpcLong::strong(kb, 128); } catch (const std::exception&) { threw = true; }
        CHECK(threw, "strong(%d) must refuse", kb);
    }
}

// Es/N0 of QPSK 2.6 dB above the unconstrained Shannon limit of the rate: over the threshold of every strong code
double safeEsn0(int kb) { return 10 * std::log10(std::pow(2.0, 2.0 * kb / 24) - 1) + 2.6; }

// Words of few bits that a base matrix has whatever its shifts: r block rows and r + 1 block columns with no edge outside those rows give a word of as many bits as
// the permanents of the r x r parts add up to (two equal columns of three neighbouring rows and the two parity columns between them: 14). A decoder near its limit
// ends in such a word now and then: it is wrong, and no signal strength brings it back. Returns the fewest bits, over at most maxRows rows.
int lightestWord(const Matrix& m, int maxRows) {
    const int mb = (int)m.size();
    std::vector<int> cols(24, 0);
    for (int r = 0; r < mb; r++) for (int j = 0; j < 24; j++) if (m[(size_t)r][(size_t)j] >= 0) cols[(size_t)j] |= 1 << r;
    int best = 1 << 30;
    for (int R = 1; R < 1 << mb; R++) {
        std::vector<int> rows, in;
        for (int i = 0; i < mb; i++) if ((R >> i) & 1) rows.push_back(i);
        const int r = (int)rows.size();
        if (r > maxRows) continue;
        for (int c : cols) if (!(c & ~R)) in.push_back(c);
        // ways[rows taken][left out one column] for the columns chosen so far: every column takes a row of its own
        std::vector<std::array<int, 2>> none((size_t)1 << r, std::array<int, 2>{0, 0});
        none[0][0] = 1;
        const auto choose = [&](const auto& self, size_t from, int left, const std::vector<std::array<int, 2>>& ways) -> void {
            if (!left) { if (ways.back()[1] > 0) best = std::min(best, ways.back()[1]); return; }
            for (size_t j = from; j + (size_t)left <= in.size(); j++) {
                std::vector<std::array<int, 2>> w(ways.size(), std::array<int, 2>{0, 0});
                for (size_t q = 0; q < w.size(); q++) {
                    w[q][1] = ways[q][0];
                    for (int i = 0; i < r; i++)
                        if (((q >> i) & 1) && ((in[j] >> rows[(size_t)i]) & 1)) for (int o = 0; o < 2; o++) w[q][(size_t)o] += ways[q ^ ((size_t)1 << i)][(size_t)o];
                }
                self(self, j + 1, left - 1, w);
            }
        };
        choose(choose, 0, r + 1, none);
    }
    return best;
}

void testNoLightWords() {
    for (int kb : {12, 13, 14}) {
        const int w = lightestWord(matrixOf(*LdpcLong::strong(kb, 410)), 6);
        printf("strong %d/24: no word of fewer than %d bits in 6 block rows\n", kb, w);
        CHECK(w >= 24, "strong %d/24 has words of %d bits", kb, w);
    }
    // the backup of M2, near its limit: lost now and then, never wrong
    const auto c = LdpcLong::strong(12, 284);
    kaalmtest::Rng r(284);
    const std::vector<uint8_t> zero((size_t)c->n(), 0);
    std::vector<uint8_t> hd((size_t)c->n());
    int lost = 0, wrong = 0;
    for (int t = 0; t < 4000; t++) {
        const auto res = c->decodeFast(awgnLlr(zero, safeEsn0(12) - 1.5, r).data(), nullptr, hd.data());
        if (!res.converged) lost++; else if (hd != zero) wrong++;
    }
    printf("strong 12/24 Z 284 near its limit: %d of 4000 lost, %d wrong\n", lost, wrong);
    CHECK(lost > 0 && lost < 2000 && wrong == 0, "strong 12/24 Z 284: %d lost, %d wrong of 4000", lost, wrong);
}

void testStrongNoise() {
    for (int kb = kStrongMinKb; kb <= kStrongMaxKb; kb++)
        for (int Z : {128, 512}) {
            const auto c = LdpcLong::strong(kb, Z);
            kaalmtest::Rng r((uint64_t)(kb * 7 + Z));
            for (int t = 0; t < 3; t++) {
                const std::vector<uint8_t> info = randomBits(c->k(), r);
                std::vector<uint8_t> cw((size_t)c->n()), hd((size_t)c->n());
                c->encode(info.data(), cw.data());
                const std::vector<float> l = awgnLlr(cw, safeEsn0(kb) + (Z < 512 ? 0.6 : 0), r);
                int raw = 0;
                for (size_t i = 0; i < cw.size(); i++) raw += (l[i] < 0) != (cw[i] != 0);
                const auto res = c->decodeFast(l.data(), nullptr, hd.data());
                CHECK(raw > 0 && res.converged && hd == cw, "strong %d/24 Z %d: round trip, %d raw errors, %d iterations", kb, Z, raw, res.iterations);
            }
        }
}

void testFastAgrees() {
    int good = 0, bad = 0;
    auto compare = [&](const LdpcLong& c, const std::vector<float>& l, int kb) {
        std::vector<float> pa(l.size()), pb(l.size());
        std::vector<uint8_t> ha(l.size()), hb(l.size());
        const auto a = c.decode(l.data(), pa.data(), ha.data(), 30, 0.75f);
        const auto b = c.decodeFast(l.data(), pb.data(), hb.data(), 30, 0.75f);
        CHECK(a.converged == b.converged && a.iterations == b.iterations && ha == hb && pa == pb, "decodeFast differs from decode: %d/24 Z %d", kb, c.Z());
        (a.converged ? good : bad)++;
    };
    for (int kb = kStrongMinKb; kb <= kStrongMaxKb; kb++)
        for (int Z : {61, 200}) {
            const auto c = LdpcLong::strong(kb, Z);
            const LdpcLong first(kb, Z, 0xC0FFEEu);
            for (const LdpcLong* code : {c.get(), &first}) {
                kaalmtest::Rng r((uint64_t)(kb * 31 + Z));
                std::vector<uint8_t> cw((size_t)code->n());
                code->encode(randomBits(code->k(), r).data(), cw.data());
                for (double d : {-3.0, -1.0, 0.0, 1.0}) {
                    std::vector<float> l = awgnLlr(cw, safeEsn0(kb) + d, r);
                    compare(*code, l, kb);
                    for (float& x : l) x = std::round(x);   // whole numbers: many equal magnitudes and zeros
                    compare(*code, l, kb);
                }
            }
        }
    CHECK(good > 20 && bad > 20, "both outcomes must occur: %d decoded, %d not", good, bad);
}

// a whole slot through the mapper in the strong family
void testStrongMapper() {
    int done = 0;
    for (ProfileId id : allProfiles()) {
        BroadcastProfile p = profileById(id);
        if (familyAvailable(p, CodeFamily::Strong)) p = profileWithFamily(p.id, CodeFamily::Strong); else p.family = CodeFamily::Strong;
        bool has = true;
        for (int i = 0; i < p.numLevels; i++) has = has && p.levels[i].kb >= kStrongMinKb;
        if (!has) continue;
        const MultilevelMapper m(p, 0);
        kaalmtest::Rng r((uint64_t)id + 9);
        for (const LevelPlan& lp : m.levels()) {
            std::vector<uint8_t> v(lp.infoBytes);
            for (auto& x : v) x = (uint8_t)(r.next() >> 24);
            const std::vector<uint8_t> bits = m.levelBits(lp.level, v);
            const auto d = m.decodeLevel(lp.level, awgnLlr(bits, safeEsn0(lp.kb) + 3, r));
            CHECK(d.allOk() && d.infoBytes == v && d.hardBits == bits, "%s level %d: %d of %d codewords", p.name, lp.level, d.codewordsOk, d.codewords);
        }
        done++;
    }
    CHECK(done > 0, "no profile tried");
}

struct Point { double fer = 0, us = 0, iters = 0; };
Point run(const LdpcLong& c, bool strong, double esn0, int trials) {
    kaalmtest::Rng r((uint64_t)std::lround(esn0 * 100 + 5000));
    Point p;
    double t = 0;
    int bad = 0;
    std::vector<uint8_t> cw((size_t)c.n()), hd((size_t)c.n());
    for (int i = 0; i < trials; i++) {
        c.encode(randomBits(c.k(), r).data(), cw.data());
        const std::vector<float> l = awgnLlr(cw, esn0, r);
        const clock_t a = clock();
        const auto res = strong ? c.decodeFast(l.data(), nullptr, hd.data(), 50) : c.decode(l.data(), nullptr, hd.data(), 40);   // as decodeLevel calls them
        t += (double)(clock() - a) / CLOCKS_PER_SEC;
        p.iters += (double)res.iterations / trials;
        bad += hd != cw;
    }
    p.fer = (double)bad / trials;
    p.us = t * 1e6 / ((double)trials * c.k());
    return p;
}
double esn0At(const LdpcLong& c, bool strong, double target, double from, int trials) {   // 0.1 dB steps, log-interpolated
    double last = 1;
    for (double s = from;; s += 0.1) {
        const double f = std::max(run(c, strong, s, trials).fer, 0.2 / trials);
        if (f <= target) return last >= 1 ? s : s - 0.1 * std::log(target / f) / std::log(last / f);
        last = f;
    }
}
void measure() {
    const bool all = std::atoi(std::getenv("KAALM_STRONG_MEASURE")) > 1;
    for (int kb = kStrongMinKb; kb <= kStrongMaxKb; kb++) {
        if (!all && kb != 12 && kb != 18) continue;
        const LdpcLong a(kb, 128, 0xC0FFEEu);
        const auto b = LdpcLong::strong(kb, 512);
        const double from = safeEsn0(kb) - 2.6;
        const double sa = esn0At(a, false, 0.05, from, all ? 600 : 4000), sb = esn0At(*b, true, 0.05, from, all ? 200 : 1000);
        if (all) { printf("rate %d/24: first %.2f dB, strong %.2f dB, gain %.2f dB\n", kb, sa, sb, sa - sb); fflush(stdout); continue; }
        const double s4 = esn0At(a, false, 1 - std::pow(0.95, 0.25), from, 4000);   // four codewords of 3072 carry what one of 12288 does
        printf("rate %d/24: Es/N0 at 5 %% codeword failure: first (3072) %.2f dB, strong (12288) %.2f dB, gain %.2f dB; same 12288 bits: %.2f dB, gain %.2f dB\n", kb, sa, sb, sa - sb, s4, s4 - sb);
        for (double s : {sa, sa + 1, from - 2}) {
            const Point x = run(a, false, s, 800), y = run(*b, true, s, 200), z = run(a, false, s, 800);
            const double us = std::min(x.us, z.us);
            printf("  at %.2f dB: first %.4f us/bit (%.1f iterations), strong %.4f us/bit (%.1f iterations), ratio %.2f\n", s, us, x.iters, y.us, y.iters, y.us / us);
        }
        const Point y = run(*b, true, sb, 300), x = run(a, false, sa, 1000);
        printf("  each at its own threshold: first %.4f, strong %.4f us/bit (%.1f iterations), ratio %.2f\n", x.us, y.us, y.iters, y.us / x.us);
    }
}
}  // namespace

int main() {
    testFirstUnchanged();
    testStrongStructure();
    testNoLightWords();
    testStrongNoise();
    testFastAgrees();
    testStrongMapper();
    if (std::getenv("KAALM_STRONG_MEASURE")) measure();
    printf(g_fail ? "FAILED (%d)\n" : "ok\n", g_fail);
    return g_fail ? 1 : 0;
}
#endif
