// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#include "dect2/kaalm/ldpc_long.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <numeric>
#include <stdexcept>

namespace dect2::kaalm {

namespace {
struct Rng {
    uint64_t s;
    explicit Rng(uint64_t seed) : s(seed * 0x9E3779B97F4A7C15ull + 0x1234567ull) {}
    uint32_t next() {
        s ^= s << 13; s ^= s >> 7; s ^= s << 17;
        return (uint32_t)(s >> 16);
    }
};
struct StrongRow { int kb; uint16_t col[kStrongMaxKb]; };
const StrongRow kStrong[] = {
#include "ldpc_strong.inc"
};
}  // namespace

LdpcLong::LdpcLong(LdpcRate rate, int Z, uint32_t seed)
    : LdpcLong(rate == LdpcRate::R13 ? 8 : rate == LdpcRate::R12 ? 12 : rate == LdpcRate::R23 ? 16 : 18, Z, seed) {}

LdpcLong::LdpcLong(int infoBlocks, int Z, uint32_t seed) : Z_(Z) {
    if (Z < 8) throw std::invalid_argument("ldpc Z");
    if (infoBlocks < 1 || infoBlocks > 21) throw std::invalid_argument("ldpc rate");   // 22 leaves 2 parity rows for 3 edges per column: no valid code
    kb_ = infoBlocks;
    mb_ = nb_ - kb_;
    const int dv = (kb_ <= 8) ? 4 : 3;
    std::vector<std::vector<int>> sh(mb_, std::vector<int>(nb_, -1));
    // parity part: column kb is weight 3 (shift 1, 0, 1), the others a dual diagonal of shift 0
    const int mid = mb_ / 2;
    sh[0][kb_] = 1; sh[mid][kb_] = 0; sh[mb_ - 1][kb_] = 1;
    for (int j = 1; j < mb_; j++) { sh[j - 1][kb_ + j] = 0; sh[j][kb_ + j] = 0; }

    auto makes4Cycle = [&](int r, int c, int s) {
        for (int c2 = 0; c2 < nb_; c2++) {
            if (c2 == c || sh[r][c2] < 0) continue;
            for (int r2 = 0; r2 < mb_; r2++) {
                if (r2 == r || sh[r2][c] < 0 || sh[r2][c2] < 0) continue;
                const int d = ((s - sh[r][c2] + sh[r2][c2] - sh[r2][c]) % Z_ + 2 * Z_) % Z_;
                if (d == 0) return true;
            }
        }
        return false;
    };
    std::vector<int> deg(mb_, 0);
    for (int r = 0; r < mb_; r++) for (int c = kb_; c < nb_; c++) if (sh[r][c] >= 0) deg[r]++;
    Rng rng(seed);
    for (int c = 0; c < kb_; c++) {
        for (int e = 0; e < dv; e++) {
            // rows not yet used by this column, lowest degree first (random tie break)
            std::vector<std::pair<uint32_t, int>> cand;
            for (int r = 0; r < mb_; r++)
                if (sh[r][c] < 0) cand.push_back({(uint32_t)deg[r] * 65536u + (rng.next() & 0xffff), r});
            std::sort(cand.begin(), cand.end());
            bool placed = false;
            int fallbackRow = cand.front().second, fallbackShift = (int)(rng.next() % Z_);
            for (const auto& pr : cand) {
                const int r = pr.second;
                for (int tries = 0; tries < 64; tries++) {
                    const int s = (int)(rng.next() % Z_);
                    if (!makes4Cycle(r, c, s)) { sh[r][c] = s; deg[r]++; placed = true; break; }
                }
                if (placed) break;
            }
            if (!placed) { sh[fallbackRow][c] = fallbackShift; deg[fallbackRow]++; }
        }
    }
    rows_.resize(mb_);
    for (int r = 0; r < mb_; r++)
        for (int c = 0; c < nb_; c++)
            if (sh[r][c] >= 0) rows_[r].push_back({c, sh[r][c]});
}

std::shared_ptr<const LdpcLong> LdpcLong::strong(int kb, int Z) {
    static std::mutex mu;
    static std::map<std::pair<int, int>, std::shared_ptr<const LdpcLong>> cache;
    if (Z < 8) throw std::invalid_argument("ldpc Z");
    const StrongRow* row = nullptr;
    for (const StrongRow& r : kStrong) if (r.kb == kb) row = &r;
    if (!row) throw std::invalid_argument("ldpc: no strong code of this rate");
    std::lock_guard<std::mutex> lk(mu);
    auto& slot = cache[{kb, Z}];
    if (slot) return slot;
    std::shared_ptr<LdpcLong> c(new LdpcLong());
    c->Z_ = Z; c->kb_ = kb; c->mb_ = c->nb_ - kb;
    const int mb = c->mb_, nb = c->nb_;
    std::vector<std::vector<int>> sh(mb, std::vector<int>(nb, -1));
    sh[0][kb] = 1; sh[mb / 2][kb] = 0; sh[mb - 1][kb] = 1;   // the parity part of the first family
    for (int j = 1; j < mb; j++) { sh[j - 1][kb + j] = 0; sh[j][kb + j] = 0; }
    // the shifts s of edge (r, c) that would close a 4-cycle (2) or a 6-cycle (1) with the edges placed so far
    std::vector<uint8_t> bad((size_t)Z);
    auto mark = [&](int s, uint8_t v) { uint8_t& b = bad[(size_t)(((s % Z) + Z) % Z)]; b = std::max(b, v); };
    Rng rng(0xC0FFEEu);
    for (int col = 0; col < kb; col++)
        for (int r = 0; r < mb; r++) {
            if (!((row->col[col] >> r) & 1)) continue;
            std::fill(bad.begin(), bad.end(), (uint8_t)0);
            for (int r2 = 0; r2 < mb; r2++) {
                if (r2 == r || sh[r2][col] < 0) continue;
                for (int c2 = 0; c2 < nb; c2++) {
                    if (c2 == col || sh[r2][c2] < 0) continue;
                    const int a = sh[r2][col] - sh[r2][c2];
                    if (sh[r][c2] >= 0) mark(a + sh[r][c2], 2);
                    for (int r3 = 0; r3 < mb; r3++) {
                        if (r3 == r || r3 == r2 || sh[r3][c2] < 0) continue;
                        for (int c3 = 0; c3 < nb; c3++)
                            if (c3 != col && c3 != c2 && sh[r3][c3] >= 0 && sh[r][c3] >= 0) mark(a + sh[r3][c2] - sh[r3][c3] + sh[r][c3], 1);
                    }
                }
            }
            const uint8_t least = *std::min_element(bad.begin(), bad.end());
            int s = (int)(rng.next() % (uint32_t)Z);
            while (bad[(size_t)s] != least) s = (int)(rng.next() % (uint32_t)Z);
            sh[r][col] = s;
        }
    c->rows_.resize(mb);
    for (int r = 0; r < mb; r++)
        for (int j = 0; j < nb; j++)
            if (sh[r][j] >= 0) c->rows_[r].push_back({j, sh[r][j]});
    slot = c;
    return slot;
}

int LdpcLong::shiftAt(int row, int col) const {
    for (const Entry& e : rows_.at((size_t)row)) if (e.col == col) return e.shift;
    return -1;
}

int LdpcLong::fourCycles() const {
    int bad = 0;
    for (int r = 0; r < mb_; r++)
        for (int r2 = r + 1; r2 < mb_; r2++)
            for (const Entry& a : rows_[r])
                for (const Entry& b : rows_[r])
                    if (a.col < b.col)
                        for (const Entry& a2 : rows_[r2])
                            if (a2.col == a.col)
                                for (const Entry& b2 : rows_[r2])
                                    if (b2.col == b.col && (((a.shift - b.shift + b2.shift - a2.shift) % Z_ + 2 * Z_) % Z_) == 0) bad++;
    return bad;
}

void LdpcLong::encode(const uint8_t* info, uint8_t* cw) const {
    const int Z = Z_;
    std::copy(info, info + k(), cw);
    std::vector<std::vector<uint8_t>> lam(mb_, std::vector<uint8_t>(Z, 0));
    for (int r = 0; r < mb_; r++)
        for (const Entry& e : rows_[r])
            if (e.col < kb_)
                for (int z = 0; z < Z; z++) { int q = z + e.shift; if (q >= Z) q -= Z; lam[r][z] ^= info[e.col * Z + q] & 1; }   // shifts are in [0, Z)
    std::vector<std::vector<uint8_t>> p(mb_, std::vector<uint8_t>(Z, 0));
    for (int r = 0; r < mb_; r++) for (int z = 0; z < Z; z++) p[0][z] ^= lam[r][z];
    const int mid = mb_ / 2;
    for (int z = 0; z < Z; z++) p[1][z] = lam[0][z] ^ p[0][(z + 1) % Z];
    for (int r = 1; r + 1 < mb_; r++)
        for (int z = 0; z < Z; z++) p[r + 1][z] = lam[r][z] ^ p[r][z] ^ (r == mid ? p[0][z] : 0);
    for (int j = 0; j < mb_; j++) std::copy(p[j].begin(), p[j].end(), cw + (size_t)(kb_ + j) * Z);
}

bool LdpcLong::checkSyndrome(const uint8_t* cw) const {
    for (int r = 0; r < mb_; r++)
        for (int z = 0; z < Z_; z++) {
            int s = 0;
            for (const Entry& e : rows_[r]) { int q = z + e.shift; if (q >= Z_) q -= Z_; s ^= cw[e.col * Z_ + q] & 1; }
            if (s) return false;
        }
    return true;
}

LdpcLong::Result LdpcLong::decode(const float* llr, float* post, uint8_t* hard, int maxIter, float alpha) const {
    const int Z = Z_, N = n();
    std::vector<float> L(llr, llr + N);
    std::vector<std::vector<float>> c2v(mb_);
    for (int r = 0; r < mb_; r++) c2v[r].assign(rows_[r].size() * (size_t)Z, 0.f);
    std::vector<uint8_t> hd(N);
    Result res;
    auto hardAndCheck = [&]() {
        for (int i = 0; i < N; i++) hd[i] = L[i] < 0 ? 1 : 0;
        return checkSyndrome(hd.data());
    };
    if (hardAndCheck()) res.converged = true;
    for (int it = 0; it < maxIter && !res.converged; it++) {
        res.iterations = it + 1;
        for (int r = 0; r < mb_; r++) {
            const std::vector<Entry>& ents = rows_[r];
            const size_t D = ents.size();
            for (int z = 0; z < Z; z++) {
                float t[32];
                int idx[32];
                float m1 = 1e30f, m2 = 1e30f;
                int im = -1, sgn = 0;
                for (size_t e = 0; e < D; e++) {
                    int q = z + ents[e].shift; if (q >= Z) q -= Z;   // shifts are in [0, Z): no division in the hot loop
                    const int v = ents[e].col * Z + q;
                    idx[e] = v;
                    t[e] = L[v] - c2v[r][e * Z + z];
                    const float a = std::fabs(t[e]);
                    if (t[e] < 0) sgn ^= 1;
                    if (a < m1) { m2 = m1; m1 = a; im = (int)e; } else if (a < m2) m2 = a;
                }
                for (size_t e = 0; e < D; e++) {
                    const float mag = alpha * ((int)e == im ? m2 : m1);
                    const int sg = sgn ^ (t[e] < 0 ? 1 : 0);
                    const float nv = sg ? -mag : mag;
                    c2v[r][e * Z + z] = nv;
                    L[idx[e]] = t[e] + nv;
                }
            }
        }
        if (hardAndCheck()) res.converged = true;
    }
    if (post) std::copy(L.begin(), L.end(), post);
    if (hard) { hardAndCheck(); std::copy(hd.begin(), hd.end(), hard); }
    return res;
}

LdpcLong::Result LdpcLong::decodeFast(const float* llr, float* post, uint8_t* hard, int maxIter, float alpha) const {
    const int Z = Z_, N = n();
    size_t maxD = 0, edges = 0;
    for (const auto& r : rows_) { maxD = std::max(maxD, r.size()); edges += r.size(); }
    std::vector<float> L(llr, llr + N), c2v(edges * (size_t)Z, 0.f), t(maxD * (size_t)Z), m1((size_t)Z), m2((size_t)Z);
    std::vector<uint32_t> sg((size_t)Z);
    Result res;
    // the sign of every check: a zero LLR counts as bit 0, like the hard decision
    auto syndromeOk = [&]() {
        for (const std::vector<Entry>& ents : rows_) {
            std::fill(sg.begin(), sg.end(), 0u);
            uint32_t* s = sg.data();
            for (const Entry& e : ents) {
                const float* c = L.data() + (size_t)e.col * Z;
                const int a = Z - e.shift;   // z + shift wraps at z = a
                for (int z = 0; z < a; z++) s[z] ^= (uint32_t)(c[z + e.shift] < 0.f);
                for (int z = a; z < Z; z++) s[z] ^= (uint32_t)(c[z - a] < 0.f);
            }
            uint32_t any = 0;
            for (int z = 0; z < Z; z++) any |= s[z];
            if (any) return false;
        }
        return true;
    };
    if (syndromeOk()) res.converged = true;
    for (int it = 0; it < maxIter && !res.converged; it++) {
        res.iterations = it + 1;
        float* cv = c2v.data();
        for (const std::vector<Entry>& ents : rows_) {
            const size_t D = ents.size();
            float* lo = m1.data();
            float* hi = m2.data();
            uint32_t* s = sg.data();
            for (int z = 0; z < Z; z++) { lo[z] = 1e30f; hi[z] = 1e30f; s[z] = 0; }
            for (size_t e = 0; e < D; e++) {
                const float* c = L.data() + (size_t)ents[e].col * Z;
                const float* m = cv + e * (size_t)Z;
                float* te = t.data() + e * (size_t)Z;
                const int sh = ents[e].shift, a = Z - sh;
                for (int z = 0; z < a; z++) te[z] = c[z + sh] - m[z];
                for (int z = a; z < Z; z++) te[z] = c[z - a] - m[z];
                for (int z = 0; z < Z; z++) {
                    const float v = std::fabs(te[z]), l = lo[z], h = hi[z];
                    const float up = v < l ? l : v;
                    hi[z] = up < h ? up : h;
                    lo[z] = v < l ? v : l;
                    s[z] ^= te[z] < 0.f ? 0x80000000u : 0u;   // a float's sign bit
                }
            }
            for (size_t e = 0; e < D; e++) {
                float* c = L.data() + (size_t)ents[e].col * Z;
                float* m = cv + e * (size_t)Z;
                float* te = t.data() + e * (size_t)Z;
                for (int z = 0; z < Z; z++) {
                    const float v = te[z], l = alpha * lo[z], h = alpha * hi[z];   // both loaded: a choice of what to load is not vectorised
                    const float mag = std::fabs(v) == lo[z] ? h : l;   // two equal smallest: hi == lo, either is right
                    const float nv = std::bit_cast<float>(std::bit_cast<uint32_t>(mag) ^ s[z] ^ (v < 0.f ? 0x80000000u : 0u));   // no branch: a choice between mag and -mag is not vectorised
                    m[z] = nv;
                    te[z] = v + nv;
                }
                const size_t sh = (size_t)ents[e].shift, a = (size_t)Z - sh;
                std::memcpy(c + sh, te, a * sizeof(float));
                std::memcpy(c, te + a, sh * sizeof(float));
            }
            cv += D * (size_t)Z;
        }
        if (syndromeOk()) res.converged = true;
    }
    if (post) std::copy(L.begin(), L.end(), post);
    if (hard) for (int i = 0; i < N; i++) hard[i] = L[(size_t)i] < 0.f ? 1 : 0;
    return res;
}

}  // namespace dect2::kaalm
