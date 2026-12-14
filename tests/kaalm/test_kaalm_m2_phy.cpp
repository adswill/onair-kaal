// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The signal layer of KAAL-M2 (docs/KAALM-M2.md): two constellations in one frame, the full part spread over several frames, the backup part whole.
//  G1 the budget, and where the cells and the spread bits sit
//  G2 without noise every piece comes back, also when the receiver starts later, for a spread of 6 and of 4
//  G3 in noise the full part needs about 15.6 dB and the backup about 6.7 dB
//  G4 a whole lost frame costs no full piece with spreading, and does without it
// and: the sender's bits are pinned, the preamble is found, a silent or missing frame does not pass for data, and the steps that look at a cell's constellation
// use that cell's own one.
#include "dect2/kaalm/m2.h"
#include "hf_channel.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <vector>

using namespace dect2::kaalm;
static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); g_fail++; } } while (0)

namespace {
constexpr int kPad = 4096;
using Bytes = std::vector<uint8_t>;

M2Profile spreadOf(int s) { M2Profile p; p.spread = s; return p; }

struct Signal {
    M2Profile p;
    std::vector<Bytes> full, backup;
    std::vector<float> x;   // kPad samples, the frames, kPad samples
    int frame = 0;
};
Signal makeSignal(int spread, int frames, uint64_t seed) {
    Signal s;
    s.p = spreadOf(spread);
    M2Sender tx(s.p);
    const OfdmModulator mod(tx.format().ofdm());
    s.frame = mod.layout().frameSamples();
    kaalmtest::Rng r(seed);
    s.x.assign(kPad, 0.f);
    for (int f = 0; f < frames; f++) {
        Bytes a(kM2FullUsedBytes), b(kM2BackupBytes);
        for (auto& v : a) v = (uint8_t)(r.next() >> 24);
        for (auto& v : b) v = (uint8_t)(r.next() >> 24);
        const std::vector<float> y = mod.modulateFrame(tx.next(a, b));
        s.x.insert(s.x.end(), y.begin(), y.end());
        s.full.push_back(a);
        s.backup.push_back(b);
    }
    s.x.insert(s.x.end(), kPad, 0.f);
    return s;
}

// The soft bits of every frame; cnDb >= 100: no noise.
std::vector<std::vector<float>> softBits(const Signal& s, double cnDb, uint64_t seed) {
    const OfdmReceiver rx(m2OfdmConfig(s.p));
    const OfdmConfig& c = rx.layout().cfg();
    std::vector<float> y = s.x;
    if (cnDb < 100) {
        kaalmtest::Watterson w;
        kaalmtest::Rng r(seed);
        y = kaalmtest::applyChannel(y, w, cnDb, rx.layout().bandwidthHz(), r, (double)c.outRms * c.outRms);
    }
    const std::vector<cf> z = analyticSignal(y.data(), y.size());
    std::vector<std::vector<float>> out;
    for (size_t f = 0; f < s.full.size(); f++) out.push_back(rx.demodulateFrame(z, kPad + (int)f * s.frame, 0).llr);
    return out;
}

struct Count { int fullHeard = 0, fullOk = 0, backupHeard = 0, backupOk = 0, wrong = 0; };
// Decodes from frame `join` on. fullHeard: pieces sent from then on whose last frame came too, backupHeard the same for backups of real pieces.
Count decode(const Signal& s, const std::vector<std::vector<float>>& soft, int join = 0) {
    M2Decoder dec(s.p);
    Count n;
    for (size_t f = (size_t)join; f < soft.size(); f++) {
        const M2Piece r = dec.push(soft[f]);
        const int64_t p = join + r.index;
        CHECK(p == (int64_t)f - (s.p.spread - 1), "piece number %lld in frame %zu", (long long)p, f);
        if (p < 0) continue;
        Bytes want = s.full[(size_t)p];
        want.resize(dec.format().fullBytes(), 0);
        n.backupHeard++;
        if (r.backupOk) { if (r.backup == s.backup[(size_t)p]) n.backupOk++; else n.wrong++; }
        if (r.fullOk && r.full != want) n.wrong++;
        if (r.index < 0) continue;   // began before the receiver did
        n.fullHeard++;
        n.fullOk += r.fullOk && r.full == want;
    }
    return n;
}

void budget() {
    const M2Format f;
    const OfdmLayout& L = f.layout();
    const LevelPlan &a = f.full().levels()[0], &b = f.backup().levels()[0];
    CHECK(M2Profile{}.spread == 6, "default spread");
    CHECK(L.dataCellsPerFrame() == 7026 && f.full().cells() == 5322 && f.backup().cells() == 1704, "cells %zu = %zu + %zu", L.dataCellsPerFrame(), f.full().cells(), f.backup().cells());
    CHECK(a.codewords == 3 && a.Z == 443 && a.kb == 18 && f.fullBytes() == 2990 && f.fullBytes() >= kM2FullUsedBytes, "full part: %d x Z %d, %zu bytes", a.codewords, a.Z, f.fullBytes());
    CHECK(b.codewords == 1 && b.Z == 284 && b.kb == 12 && b.fillerBits == 0 && f.backupBytes() == 426 && kM2BackupBytes == kControlBytes + 340, "backup: %d x Z %d, %zu bytes", b.codewords, b.Z, f.backupBytes());
    CHECK(L.bitsPerFrame() == 5322 * 6 + 1704 * 4, "bits %zu", L.bitsPerFrame());
    CHECK(L.frameSamples() == 65280 && L.cfg().fs == 48000 && L.firstBin() == 13, "frame %d samples, bin %d", L.frameSamples(), L.firstBin());
    std::vector<int> sym(29, 0), car(252, 0), all(252, 0);
    size_t at = 0;
    for (size_t j = 0; j < L.dataCellsPerFrame(); j++) {
        CHECK(L.cellBit0(j) == at, "cell %zu begins at bit %zu", j, L.cellBit0(j));
        at += (size_t)L.cellBits(j);
        all[L.cells()[j].car]++;
        if (L.isRobust(j)) { sym[L.cells()[j].sym]++; car[L.cells()[j].car]++; }
    }
    const auto [s0, s1] = std::minmax_element(sym.begin(), sym.end());
    CHECK(*s0 == 58 && *s1 == 59, "backup cells per symbol %d .. %d", *s0, *s1);
    int lo = 99, hi = 0;
    for (int k = 0; k < 252; k++) if (all[k]) { lo = std::min(lo, car[k]); hi = std::max(hi, car[k]); }
    printf("G1: %zu + %zu cells, %zu + %zu bytes; backup cells per symbol %d..%d, per carrier %d..%d\n", f.backup().cells(), f.full().cells(), f.backupBytes(), f.fullBytes(), *s0, *s1, lo, hi);
    CHECK(lo >= 4 && hi <= 10, "backup cells per carrier %d .. %d (7 is even, 5 on a carrier that has pilots)", lo, hi);
}

void delays() {
    for (int S : {6, 4}) {
        const M2Format f(spreadOf(S));
        const LevelPlan& lp = f.full().levels()[0];
        // read d back by code bit, the way a receiver sorts soft bits (whitening only changes signs)
        std::vector<float> v(f.delays().size());
        for (size_t i = 0; i < v.size(); i++) v[i] = (float)f.delays()[i] + 1;
        const std::vector<float> d = f.full().levelLlrFromFrame(0, v);
        std::vector<int> label((size_t)(6 * S), 0);
        for (size_t j = 0; j < f.layout().dataCellsPerFrame(); j++)
            for (int b = 0; b < f.layout().cellBits(j); b++) {
                const int x = f.delays()[f.layout().cellBit0(j) + (size_t)b];
                if (f.layout().isRobust(j)) CHECK(x == S - 1, "backup bit delayed %d", x);
                else label[(size_t)(b * S + x)]++;
            }
        for (int c = 0; c < lp.codewords; c++) {
            std::vector<int> word((size_t)S, 0);
            for (int k = 0; k < 24; k++) {
                std::vector<int> col((size_t)S, 0);
                for (int i = 0; i < lp.Z; i++) col[(size_t)(std::lround(std::fabs(d[(size_t)(c * lp.n + k * lp.Z + i)])) - 1)]++;
                const auto [a, b] = std::minmax_element(col.begin(), col.end());
                CHECK(*b - *a <= 1, "S %d codeword %d column %d: %d .. %d", S, c, k, *a, *b);
                for (int x = 0; x < S; x++) word[(size_t)x] += col[(size_t)x];
            }
            for (int x : word) CHECK(x == lp.n / S, "S %d codeword %d: %d bits in one frame", S, c, x);
        }
        for (int b = 0; b < 6; b++) {
            const auto [a, e] = std::minmax_element(label.begin() + b * S, label.begin() + (b + 1) * S);
            CHECK(*e - *a <= 12, "S %d label bit %d: %d .. %d", S, b, *a, *e);   // of about 5322 / S
        }
    }
    for (int S : {0, kM2MaxSpread + 1}) {
        bool threw = false;
        try { M2Format f(spreadOf(S)); } catch (const std::invalid_argument&) { threw = true; }
        CHECK(threw, "spread %d taken", S);
    }
}

void noNoise() {
    for (int S : {6, 4}) {
        const int F = 16;
        const Signal s = makeSignal(S, F, 11);
        const auto soft = softBits(s, 200, 0);
        for (int join : {0, 5}) {
            const Count n = decode(s, soft, join);
            printf("G2: spread %d from frame %d: %d of %d full, %d of %d backup\n", S, join, n.fullOk, n.fullHeard, n.backupOk, n.backupHeard);
            CHECK(n.wrong == 0 && n.fullOk == n.fullHeard && n.backupOk == n.backupHeard, "lost pieces without noise");
            CHECK(n.fullHeard == F - join - S + 1 && n.backupHeard == F - std::max(join, S - 1), "pieces heard: %d, %d", n.fullHeard, n.backupHeard);
        }
    }
}

void noise() {
    const Signal s = makeSignal(6, 25, 21);
    const struct { double cn; bool full, fullFails; } at[] = {{16.5, true, false}, {14, false, true}, {8, false, false}};
    for (const auto& q : at) {
        const Count n = decode(s, softBits(s, q.cn, 31));
        printf("G3: %.1f dB: %d of %d full, %d of %d backup\n", q.cn, n.fullOk, n.fullHeard, n.backupOk, n.backupHeard);
        CHECK(n.wrong == 0 && n.fullHeard == 20 && n.backupOk == n.backupHeard, "backup at %.1f dB", q.cn);
        if (q.full) CHECK(n.fullOk == n.fullHeard, "full part at %.1f dB", q.cn);
        if (q.fullFails) CHECK(n.fullOk == 0, "full part decodes at %.1f dB", q.cn);
    }
}

void lostFrame() {
    const int F = 16, lost = 8, runs = 4;
    for (int S : {6, 1}) {
        int full = 0, fullBad = 0, backupBad = 0, wrong = 0;
        for (int t = 0; t < runs; t++) {
            Signal s = makeSignal(S, F, 41 + (uint64_t)t);
            std::fill_n(s.x.begin() + kPad + lost * s.frame, s.frame, 0.f);   // only the channel's noise is left there
            const Count n = decode(s, softBits(s, 24, 51 + (uint64_t)t));
            full += n.fullHeard; fullBad += n.fullHeard - n.fullOk; backupBad += n.backupHeard - n.backupOk; wrong += n.wrong;
        }
        printf("G4: spread %d, %d times one frame lost: %d of %d full pieces lost, %d backups\n", S, runs, fullBad, full, backupBad);
        CHECK(wrong == 0 && backupBad == runs, "%d backups lost, %d wrong", backupBad, wrong);
        if (S == 6) CHECK(fullBad == 0, "%d full pieces lost", fullBad);
        else CHECK(fullBad == runs, "without spreading %d full pieces lost", fullBad);
    }
}

// A frame of digital silence has no soft bits, and nothing but zeros is a valid codeword: neither may come out as data or spoil the pieces around it.
void silence() {
    const Signal s = makeSignal(6, 12, 61);
    Signal quiet = s;
    std::fill_n(quiet.x.begin() + kPad + 8 * s.frame, s.frame, 0.f);
    const Count n = decode(quiet, softBits(quiet, 200, 0));
    CHECK(n.wrong == 0 && n.fullOk == n.fullHeard && n.backupOk == n.backupHeard - 1, "silent frame: %d of %d full, %d of %d backup, %d wrong", n.fullOk, n.fullHeard, n.backupOk, n.backupHeard, n.wrong);
    M2Decoder dec;
    for (int i = 0; i < 8; i++) {
        const M2Piece r = i & 1 ? dec.pushMissing() : dec.push(std::vector<float>(dec.format().layout().bitsPerFrame(), i & 2 ? NAN : 0.f));
        CHECK(!r.fullOk && !r.backupOk && r.framesHeard == 0, "nothing received, but it decoded");
    }
}

// The steps that look at a cell's constellation use the backup cells' own one.
void perCell() {
    const M2Format f;
    const OfdmLayout& L = f.layout();
    const OfdmReceiver rx(f.ofdm());
    Signal s = makeSignal(6, 1, 81);
    // Sender: the outer points of the 16 move outward too, to lower the peaks.
    std::vector<cf> z = analyticSignal(s.x.data(), s.x.size());
    OfdmFrame fr = rx.demodulateFrame(z, kPad, 0);
    int moved = 0;
    for (size_t j = 0; j < fr.eqCells.size(); j++) if (L.isRobust(j)) moved += std::fabs(fr.eqCells[j].real()) > 1.04f;   // the outer level is 0.949
    // Receiver: a weak tone on carrier 100, 16 dB under it, is noticed only when the other cells are measured from the right points.
    const double amp = f.ofdm().outRms * std::sqrt(2.0 / 252) * std::pow(10, -16 / 20.0), hz = 113 * 23.4375 + 7;
    for (size_t i = 0; i < s.x.size(); i++) s.x[i] += (float)(amp * std::cos(2 * 3.14159265358979 * hz * (double)i / 48000));
    z = analyticSignal(s.x.data(), s.x.size());
    fr = rx.demodulateFrame(z, kPad, 0);
    double on = 0, off = 0;
    int nOn = 0, nOff = 0;
    for (size_t j = 0; j < fr.eqCells.size(); j++) {
        const int k = L.cells()[j].car;
        if (k == 100) { on += fr.cellNoiseVar[j]; nOn++; } else if (std::abs(k - 100) > 40) { off += fr.cellNoiseVar[j]; nOff++; }
    }
    printf("per cell: %d backup cells moved outward; noise of the disturbed carrier %.4f, of the others %.4f\n", moved, on / nOn, off / nOff);
    CHECK(moved >= 20, "only %d outer points of the backup cells moved", moved);
    CHECK(on / nOn > 0.02 + off / nOff, "the disturbed carrier was not noticed");
}

void format() {
    const Signal s = makeSignal(6, 2, 71);
    M2Sender tx(s.p);
    uint64_t h = 0xcbf29ce484222325ull;
    for (int f = 0; f < 2; f++) for (uint8_t b : tx.next(s.full[(size_t)f], s.backup[(size_t)f])) { h ^= b; h *= 0x100000001b3ull; }
    CHECK(h == 0x4cd281a74e079a42ull, "the bits of a frame changed: 0x%016llx", (unsigned long long)h);

    // found by its preamble with a carrier offset, and by nothing that knows the levels' words only
    const OfdmReceiver rx(tx.format().ofdm());
    const OfdmReceiver medium(ofdmConfigFor(profileWithLevel(widthProfileId(1, 3, SignalVariant::Strong), ProtectionLevel::Medium)));
    kaalmtest::Watterson w;
    w.cfoHz = 700;
    kaalmtest::Rng r(72);
    const std::vector<float> y = kaalmtest::applyChannel(s.x, w, 8, rx.layout().bandwidthHz(), r);
    const std::vector<cf> z = analyticSignal(y.data(), y.size());
    const OfdmAcq a = rx.acquire(z);
    CHECK(a.found && (a.frameStart - kPad + 8) % s.frame <= 16 && std::fabs(a.cfoHz - 700) < 3, "found %d at %d, offset %.1f", a.found, a.frameStart, a.cfoHz);
    const OfdmReceiver old(ofdmConfigFor(profileWithFamily(widthProfileId(1, 3, SignalVariant::Strong), CodeFamily::Strong)));
    const OfdmSearch q = old.search(z, false, {&medium});
    CHECK(q.unknownWord == M2Profile{}.preambleWord, "a 1.9 receiver sees word %d", q.unknownWord);
}
}  // namespace

int main() {
    budget();
    delays();
    format();
    noNoise();
    noise();
    lostFrame();
    silence();
    perCell();
    printf(g_fail ? "FAILED (%d)\n" : "ok\n", g_fail);
    return g_fail ? 1 : 0;
}
