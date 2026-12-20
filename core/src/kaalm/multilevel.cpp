// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#include "dect2/kaalm/multilevel.h"
#include "dect2/kaalm/framing.h"
#include "dect2/kaalm/rxprof.h"
#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <mutex>
#include <numeric>
#include <stdexcept>

namespace dect2::kaalm {

static std::vector<uint8_t> slotOfCellsBuild(size_t numCells, int slots);

// The same answer for the same arguments, so it is built once: every frame of every receiver and test asked for it again.
std::vector<uint8_t> slotOfCells(size_t numCells, int slots) {
    static std::mutex mu;
    static std::map<std::pair<size_t, int>, std::shared_ptr<const std::vector<uint8_t>>> cache;
    const std::pair<size_t, int> key(numCells, slots);
    {
        std::lock_guard<std::mutex> lk(mu);
        const auto it = cache.find(key);
        if (it != cache.end()) return *it->second;
    }
    auto v = std::make_shared<const std::vector<uint8_t>>(slotOfCellsBuild(numCells, slots));
    std::lock_guard<std::mutex> lk(mu);
    if (cache.size() >= 64) cache.clear();
    cache.emplace(key, v);
    return *v;
}

static std::vector<uint8_t> slotOfCellsBuild(size_t numCells, int slots) {
    std::vector<uint8_t> r(numCells, 0);
    if (slots <= 1) return r;
    uint64_t s = 0x4B41414D534C4F54ull;   // xorshift stream, fixed
    if (slots == 2) {
        for (size_t i = 0; i + 1 < numCells; i += 2) {
            s ^= s << 13; s ^= s >> 7; s ^= s << 17;
            const bool swap = (s >> 20) & 1;
            r[i] = swap ? 1 : 0;
            r[i + 1] = swap ? 0 : 1;
        }
        return r;
    }
    // N slots: every run of N consecutive cells holds each slot once, in a pseudo-random order (the cells of one slot are spread
    // evenly over the frame, which the time/frequency interleaving wants); the last partial run takes the first slots of a shuffle,
    // so slots differ by at most one cell.
    std::vector<uint8_t> perm((size_t)slots);
    for (size_t i = 0; i < numCells; i += (size_t)slots) {
        for (int k = 0; k < slots; k++) perm[k] = (uint8_t)k;
        for (int k = slots - 1; k > 0; k--) {
            s ^= s << 13; s ^= s >> 7; s ^= s << 17;
            std::swap(perm[k], perm[(s >> 20) % (uint64_t)(k + 1)]);
        }
        for (int k = 0; k < slots && i + (size_t)k < numCells; k++) r[i + k] = perm[k];
    }
    return r;
}

std::vector<uint8_t> slotOfCellsWeighted(size_t numCells, const std::vector<int>& weights) {
    std::vector<uint8_t> r(numCells, 0);
    int64_t total = 0;
    for (int w : weights) total += w;
    if (weights.size() <= 1 || total <= 0) return r;
    // each cell goes to the station that is furthest behind its share; a fixed pseudo-random offset per station breaks up the pattern, so
    // no station's cells line up with the pilot grid
    uint64_t x = 0x4B41414D534C4F54ull;
    std::vector<int64_t> owed(weights.size(), 0);
    for (size_t i = 0; i < numCells; i++) {
        size_t best = 0;
        int64_t bestKey = INT64_MIN;
        for (size_t s = 0; s < weights.size(); s++) {
            owed[s] += weights[s];
            x ^= x << 13; x ^= x >> 7; x ^= x << 17;
            const int64_t key = owed[s] * 4 + (int64_t)((x >> 20) % (uint64_t)total);
            if (key > bestKey) { bestKey = key; best = s; }
        }
        owed[best] -= total;
        r[i] = (uint8_t)best;
    }
    return r;
}

namespace {
// The label bit (0 .. 5: I axis MSB first, then Q) that each of the 24 block columns of a strong codeword goes to with the uneven 64-QAM levels:
// four columns each. Found by a search for the code of rate 18/24. Part of the signal format.
constexpr uint8_t kShapedColumns[24] = {0, 1, 3, 4, 4, 0, 5, 3, 2, 3, 4, 1, 5, 4, 0, 3, 0, 1, 1, 5, 2, 2, 5, 2};

// The same for the points on rings (ofdm.h: ringMap; 0 .. 3: the place on the ring, 4 and 5: the ring), found by the same kind of search.
constexpr uint8_t kRingColumns[24] = {0, 0, 4, 5, 1, 0, 1, 4, 1, 2, 2, 4, 2, 1, 0, 3, 2, 4, 5, 3, 3, 5, 5, 3};
// The two label bits that the channel carries worst: the last one of each axis; on rings, whether a point is the outer or inner one of its pair, and the last ring bit.
bool lowBit(const BroadcastProfile& p, int column) { return p.rings64 ? kRingColumns[column] == 3 || kRingColumns[column] == 5 : kShapedColumns[column] % 3 == 2; }

// Position in the codeword of the bit at each label bit position: cells in order, six bits a cell. The bits of a cell come from different
// columns and from different rows inside them.
std::vector<uint32_t> shapedOrder(int n, const uint8_t (&columns)[24]) {
    const int Z = n / 24;
    int column[6][4], used[6] = {};
    for (int k = 0; k < 24; k++) { const int b = columns[k]; column[b][used[b]++] = k; }
    std::vector<uint32_t> r((size_t)n);
    for (int cell = 0; cell < 4 * Z; cell++)
        for (int b = 0; b < 6; b++) {
            const int turn = cell / Z;
            r[(size_t)cell * 6 + b] = (uint32_t)(column[b][(turn + b) % 4] * Z + (cell % Z + b * 37 + turn * 11) % Z);
        }
    return r;
}
}  // namespace

MultilevelMapper::MultilevelMapper(const BroadcastProfile& p, int slot) : p_(p), slot_(slot) {
    if (slot < 0 || slot >= p.slots) throw std::invalid_argument("kaalm: slot");
    const ProfileBudget b = computeBudget(p);
    plan_ = b.slots[slot].levels;
    bps_ = p.bitsPerCell();
    const std::vector<uint8_t> so = slotOfCells(b.dataCells, p.slots);
    for (size_t j = 0; j < so.size(); j++) if (so[j] == slot) { cellIdx_.push_back((uint32_t)j); bit0_.push_back((uint32_t)(j * bps_)); }
    setup();
    if (p.family == CodeFamily::Strong) spread(predictableBytes(p, b.slots[slot]));
}

MultilevelMapper::MultilevelMapper(const BroadcastProfile& part, const OfdmLayout& frame, bool robust, const std::vector<ByteRange>& predictable) : p_(part), slot_(0), bps_(part.bitsPerCell()) {
    for (size_t j = 0; j < frame.dataCellsPerFrame(); j++) {
        if (frame.isRobust(j) != robust) continue;
        if (frame.cellBits(j) != bps_) throw std::invalid_argument("kaalm: bits per cell of this part");
        cellIdx_.push_back((uint32_t)j);
        bit0_.push_back((uint32_t)frame.cellBit0(j));
    }
    plan_ = levelPlans(p_, cellIdx_.size());
    setup();
    spread(predictable);
}

// The predictable bits go to the codewords in turn and inside a codeword to the info bits on the lowest label level, evenly over them: the channel carries
// those worst, so it loses least by sending there what is known. The other bits fill the places left, in order. Part of the signal format.
void MultilevelMapper::spread(const std::vector<ByteRange>& predictable) {
    const LevelPlan& lp = plan_.at(0);
    const size_t C = (size_t)lp.codewords, k = (size_t)lp.k;
    std::vector<uint8_t> first(lp.infoBytes, 0);
    size_t bits = 0;
    for (const ByteRange& r : predictable)
        for (size_t i = r.from; i < std::min(r.to, first.size()); i++) if (!first[i]) { first[i] = 1; bits += 8; }
    if (!bits) return;
    std::vector<uint32_t> low;
    for (int i = 0; i < lp.k; i++) if (p_.shaped64 || p_.rings64 ? lowBit(p_, i / lp.Z) : i % lp.axisBits == lp.axisBits - 1) low.push_back((uint32_t)i);
    const size_t each = std::min((bits + C - 1) / C, low.size());
    std::vector<uint32_t> at(C * k, 0);
    std::vector<uint8_t> used(C * k, 0), placed(C * k, 0);
    size_t q = 0;
    for (size_t i = 0; i < lp.infoBytes * 8 && q < each * C; i++)
        if (first[i >> 3]) {
            at[i] = (uint32_t)(q % C * k + low[q / C * low.size() / each]);
            used[at[i]] = placed[i] = 1;
            q++;
        }
    size_t to = 0;
    for (size_t i = 0; i < at.size(); i++)
        if (!placed[i]) { while (used[to]) to++; at[i] = (uint32_t)to++; }
    infoAt_[0] = std::move(at);
}

void MultilevelMapper::setup() {
    infoAt_.resize(plan_.size());
    for (const auto& lp : plan_) {
        if (p_.family == CodeFamily::Strong) codes_.push_back(LdpcLong::strong(lp.kb, lp.Z));
        else codes_.push_back(std::make_shared<LdpcLong>(lp.kb, lp.Z, levelSeed(lp.level)));
        std::vector<uint32_t> order(lp.bitsAvail);
        std::iota(order.begin(), order.end(), 0u);
        if (p_.shaped64 || p_.rings64) {
            const std::vector<uint32_t> one = shapedOrder(lp.n, p_.rings64 ? kRingColumns : kShapedColumns);
            for (size_t i = 0; i < (size_t)lp.codewords * lp.n; i++) order[i] = (uint32_t)(i / lp.n * lp.n) + one[i % lp.n];
        }
        order_.push_back(std::move(order));
        // whitening of the coded bits: an unused payload (0xFF filler, zero filler bits) would otherwise map every carrier to the same
        // constellation point, which piles the carriers up into a pulse and the clipper then destroys the symbol
        std::vector<uint8_t> w(lp.bitsAvail);
        uint64_t x = 0x9E3779B97F4A7C15ull ^ ((uint64_t)(lp.level + 1) * 0xBF58476D1CE4E5B9ull);
        for (auto& b : w) { x ^= x << 13; x ^= x >> 7; x ^= x << 17; b = (uint8_t)((x >> 29) & 1); }
        white_.push_back(std::move(w));
    }
}

std::vector<uint8_t> MultilevelMapper::levelBits(int level, const std::vector<uint8_t>& infoBytes) const {
    const LevelPlan& lp = plan_.at(level);
    std::vector<uint8_t> out(lp.bitsAvail, 0);
    std::vector<uint8_t> info((size_t)lp.codewords * lp.k, 0), cw(lp.n);
    const std::vector<uint32_t>& at = infoAt_[(size_t)level];
    for (size_t bit = 0; bit < std::min(lp.infoBytes, infoBytes.size()) * 8; bit++) info[at.empty() ? bit : at[bit]] = (infoBytes[bit >> 3] >> (7 - (bit & 7))) & 1;
    for (int c = 0; c < lp.codewords; c++) {
        codes_[level]->encode(info.data() + (size_t)c * lp.k, cw.data());
        std::copy(cw.begin(), cw.end(), out.begin() + (size_t)c * lp.n);
    }
    return out;
}

void MultilevelMapper::encode(const std::vector<std::vector<uint8_t>>& info, std::vector<uint8_t>& frameBits) const {
    const int h = bps_ / 2;
    for (size_t l = 0; l < plan_.size(); l++) {
        const LevelPlan& lp = plan_[l];
        const std::vector<uint8_t> bits = levelBits((int)l, l < info.size() ? info[l] : std::vector<uint8_t>());
        size_t pos = 0;
        for (size_t i = 0; i < cellIdx_.size(); i++) {
            const size_t base = bit0_[i];
            for (int axis = 0; axis < 2; axis++)
                for (int b = 0; b < lp.axisBits; b++) { frameBits[base + axis * h + lp.axisBitOffset + b] = bits[order_[l][pos]] ^ white_[l][pos]; pos++; }
        }
    }
}

void MultilevelMapper::placeLevel(int level, const std::vector<uint8_t>& perCodedBit, std::vector<uint8_t>& inFrame) const {
    const LevelPlan& lp = plan_.at(level);
    size_t pos = 0;
    for (const uint32_t base : bit0_)
        for (int axis = 0; axis < 2; axis++)
            for (int b = 0; b < lp.axisBits; b++) inFrame[base + axis * (bps_ / 2) + lp.axisBitOffset + b] = perCodedBit[order_[level][pos++]];
}

std::vector<float> MultilevelMapper::levelLlrFromFrame(int level, const std::vector<float>& frameLlr) const {
    const LevelPlan& lp = plan_.at(level);
    const int h = bps_ / 2;
    std::vector<float> out(lp.bitsAvail);
    size_t pos = 0;
    for (size_t i = 0; i < cellIdx_.size(); i++) {
        const size_t base = bit0_[i];
        for (int axis = 0; axis < 2; axis++)
            for (int b = 0; b < lp.axisBits; b++) { const float v = frameLlr[base + axis * h + lp.axisBitOffset + b]; out[order_[level][pos]] = white_[level][pos] ? -v : v; pos++; }
    }
    return out;
}

namespace {
// PAM amplitudes of one axis for an m-bit axis label (MSB first), taken from qamMap so the labelling cannot drift.
std::vector<float> axisTable(int m, bool shaped) {
    std::vector<float> t(1u << m);
    const int bps = 2 * m;
    for (unsigned lab = 0; lab < (1u << m); lab++) {
        uint8_t bits[6] = {};
        for (int b = 0; b < m; b++) bits[b] = (lab >> (m - 1 - b)) & 1;
        t[lab] = qamMap(bits, bps, shaped).real();
    }
    return t;
}
}  // namespace

std::vector<float> MultilevelMapper::demapLevelSic(int level, const std::vector<cf>& eqCells, float noiseVar,
                                                   const std::vector<std::vector<uint8_t>>& lowerBits,
                                                   const std::vector<float>* cellNoiseVar) const {
    const LevelPlan& lp = plan_.at(level);
    const int m = bps_ / 2;
    std::vector<float> out(lp.bitsAvail);
    size_t o = 0;
    if (p_.rings64) {   // one level: nothing lower to take off
        for (const uint32_t j : cellIdx_) {
            float llr[6];
            ringDemap(eqCells[j], cellNoiseVar && cellNoiseVar->size() == eqCells.size() ? (*cellNoiseVar)[j] : noiseVar, llr);
            for (const float v : llr) { out[order_[level][o]] = white_[level][o] ? -v : v; o++; }
        }
        return out;
    }
    const std::vector<float> tab = axisTable(m, p_.shaped64);
    std::vector<size_t> pos(level, 0);
    for (size_t i = 0; i < cellIdx_.size(); i++) {
        const cf y = eqCells[cellIdx_[i]];
        const float inv = 1.f / std::max(cellNoiseVar && cellNoiseVar->size() == eqCells.size() ? (*cellNoiseVar)[cellIdx_[i]] : noiseVar, 1e-9f);
        unsigned prefix[2] = {0, 0};   // label bits of the lower levels per axis
        for (int l = 0; l < level; l++)
            for (int axis = 0; axis < 2; axis++)
                for (int b = 0; b < plan_[l].axisBits; b++) { prefix[axis] = (prefix[axis] << 1) | ((lowerBits[l][order_[l][pos[l]]] ^ white_[l][pos[l]]) & 1); pos[l]++; }
        const int known = lp.axisBitOffset;
        const unsigned freeBits = (unsigned)(m - known);
        for (int axis = 0; axis < 2; axis++) {
            const float v = axis == 0 ? y.real() : y.imag();
            for (int b = 0; b < lp.axisBits; b++) {
                const int bitIdx = known + b;
                float d0 = 1e30f, d1 = 1e30f;
                for (unsigned rest = 0; rest < (1u << freeBits); rest++) {
                    const unsigned lab = (prefix[axis] << freeBits) | rest;
                    const float d = (v - tab[lab]) * (v - tab[lab]);
                    if ((lab >> (m - 1 - bitIdx)) & 1) d1 = std::min(d1, d); else d0 = std::min(d0, d);
                }
                out[order_[level][o]] = (d1 - d0) * inv * (white_[level][o] ? -1.f : 1.f);   // axis noise variance is noiseVar / 2; positive = bit 0
                o++;
            }
        }
    }
    return out;
}

MultilevelMapper::LevelDecode MultilevelMapper::decodeLevel(int level, const std::vector<float>& llr, int maxIter) const {
    const LevelPlan& lp = plan_.at(level);
    LevelDecode r;
    r.codewords = lp.codewords;
    r.wordOk.assign((size_t)lp.codewords, 0);
    r.hardBits.assign(lp.bitsAvail, 0);
    decodeFailed(level, llr, r, maxIter);
    return r;
}

void MultilevelMapper::decodeFailed(int level, const std::vector<float>& llr, LevelDecode& r, int maxIter) const {
    const LevelPlan& lp = plan_.at(level);
    for (int c = 0; c < lp.codewords; c++) {
        if (r.wordOk[(size_t)c]) continue;
        const float* in = llr.data() + (size_t)c * lp.n;
        uint8_t* hard = r.hardBits.data() + (size_t)c * lp.n;
        const auto res = p_.family == CodeFamily::Strong ? codes_[level]->decodeFast(in, nullptr, hard, maxIter > 0 ? maxIter : 50)
                                                         : codes_[level]->decodeFast(in, nullptr, hard, maxIter > 0 ? maxIter : 40, 0.8f);
        if (res.converged) { r.codewordsOk++; r.wordOk[(size_t)c] = 1; }
    }
    r.infoBytes.assign(lp.infoBytes, 0);
    for (size_t bit = 0; bit < lp.infoBytes * 8; bit++)
        if (r.hardBits[codedPosition(level, bit)]) r.infoBytes[bit >> 3] |= (uint8_t)(0x80 >> (bit & 7));
}

void MultilevelMapper::knownCells(int levelsDone, const std::vector<cf>& eqCells, const std::vector<std::vector<uint8_t>>& lowerBits,
                                  float confidence, std::vector<cf>& cells, std::vector<uint8_t>& known) const {
    if (p_.rings64) {
        cells.assign(eqCells.size(), cf(0, 0));
        known.assign(eqCells.size(), 0);
        size_t o = 0;
        for (const uint32_t j : cellIdx_) {
            cf x = ringNearest(eqCells[j]);
            if (levelsDone > 0) {
                uint8_t b[6];
                for (uint8_t& v : b) { v = (lowerBits[0][order_[0][o]] ^ white_[0][o]) & 1; o++; }
                x = ringMap(b);
            }
            const cf e = eqCells[j] - x;
            if (std::max(std::fabs(e.real()), std::fabs(e.imag())) <= confidence * kRingSpacing) { cells[j] = x; known[j] = 1; }
        }
        return;
    }
    const int m = bps_ / 2;
    const std::vector<float> tab = axisTable(m, p_.shaped64);
    std::vector<float> sorted(tab);
    std::sort(sorted.begin(), sorted.end());
    float spacing = sorted.size() > 1 ? sorted[1] - sorted[0] : 1.f;
    if (p_.shaped64) for (size_t i = 2; i < sorted.size(); i++) spacing = std::min(spacing, sorted[i] - sorted[i - 1]);   // uneven levels: the closest two
    cells.assign(eqCells.size(), cf(0, 0));
    known.assign(eqCells.size(), 0);
    std::vector<size_t> pos(levelsDone, 0);
    int known0 = 0;
    for (int l = 0; l < levelsDone; l++) known0 += plan_[l].axisBits;
    const unsigned freeBits = (unsigned)(m - known0);
    for (size_t i = 0; i < cellIdx_.size(); i++) {
        unsigned prefix[2] = {0, 0};
        for (int l = 0; l < levelsDone; l++)
            for (int axis = 0; axis < 2; axis++)
                for (int b = 0; b < plan_[l].axisBits; b++) { prefix[axis] = (prefix[axis] << 1) | ((lowerBits[l][order_[l][pos[l]]] ^ white_[l][pos[l]]) & 1); pos[l]++; }
        const cf y = eqCells[cellIdx_[i]];
        float pt[2];
        bool sure = true;
        for (int axis = 0; axis < 2; axis++) {
            const float v = axis == 0 ? y.real() : y.imag();
            float best = 1e30f, bp = 0;
            for (unsigned rest = 0; rest < (1u << freeBits); rest++) {
                const unsigned lab = (prefix[axis] << freeBits) | rest;
                const float d = std::fabs(v - tab[lab]);
                if (d < best) { best = d; bp = tab[lab]; }
            }
            pt[axis] = bp;
            if (best > confidence * spacing) sure = false;
        }
        if (sure) { cells[cellIdx_[i]] = cf(pt[0], pt[1]); known[cellIdx_[i]] = 1; }
    }
}

SlotDecode decodeSlotLevels(const MultilevelMapper& m, const OfdmFrame& fr0, int maxLevel, const SlotDecodeOptions& opt,
                            const std::function<OfdmFrame(const OfdmAid&)>& refine) {
    SlotDecode r;
    r.frame = fr0;
    maxLevel = std::min<int>(maxLevel, (int)m.levels().size());
    std::vector<std::vector<uint8_t>> lower;
    bool lowerOk = true;
    for (int l = 0; l < maxLevel; l++) {
        const OfdmFrame& fr = r.frame;
        const float nv = std::pow(10.f, -fr.snrDb / 10.f);
        std::vector<float> llr;
        {
            rxprof::RxStage st(rxprof::Llr);
            llr = (l == 0 || !lowerOk) ? m.levelLlrFromFrame(l, fr.llr)
                                       : m.demapLevelSic(l, fr.eqCells, nv, lower, opt.perCellNoise ? &fr.cellNoiseVar : nullptr);
        }
        {
            rxprof::RxStage st(rxprof::Ldpc);
            r.lv[l] = m.decodeLevel(l, llr);
            if (opt.again) opt.again(l, llr, r.lv[l]);
        }
        r.ok[l] = r.lv[l].allOk();
        r.levelsRun = l + 1;
        lowerOk = lowerOk && r.ok[l];
        if (!lowerOk && opt.stopOnFail) break;
        lower.push_back(r.lv[l].hardBits);
        if (lowerOk && l + 1 < maxLevel && refine && r.aidedPassesUsed < opt.aidedPasses) {
            OfdmAid aid;
            std::vector<cf> cells;
            std::vector<uint8_t> known;
            m.knownCells(l + 1, fr.eqCells, lower, opt.aidConfidence, cells, known);
            aid.cells = &cells;
            aid.known = &known;
            aid.timeHalf = opt.timeHalf;
            aid.freqHalf = opt.freqHalf;
            aid.keepNoise = true;
            rxprof::RxStage stAid(rxprof::Aided);
            OfdmFrame nf = refine(aid);
            if (nf.eqCells.size() == fr.eqCells.size()) { r.frame = std::move(nf); r.aidedPassesUsed++; }
        }
    }
    return r;
}

}  // namespace dect2::kaalm
