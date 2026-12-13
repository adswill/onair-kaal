// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KAAL-M stronger code study (measurement only: nothing here changes what the sender sends or the receiver decodes).
// 1. Always (fast): a replica of the LdpcLong construction gives the same codewords as LdpcLong; a generic QC code with a different
//    base matrix, longer codewords and punctured columns encodes to a zero syndrome.
// 2. KAALM_CODEGAIN=1: per profile and candidate code, the SNR (Es/N0 of the data cells, ideal channel knowledge) at which the level
//    of one slot fails in <= 5 % of the superframes (the 95 % criterion of profile_measured.inc), in AWGN and in moderate fading (two
//    equal paths 1 ms apart, Gaussian Doppler 0.5 Hz, on the profile's real cell grid and interleaver), plus decoder time per info bit.
//    Candidates: base (LdpcLong as shipped), dec-nms (alpha 0.75, 100 iterations), dec-bp (layered sum-product, 50 iterations), long
//    codewords (n <= 6144 / 12288), opt (base matrix optimised by protograph EXIT on BIAWGN, same 24 columns and edge budget +25 %),
//    opt-p2 (optimised, 2 punctured high-degree columns), opt-long (opt at n <= 12288). Filters: KAALM_CG_PROF (ids, default 30,31,13,22),
//    KAALM_CG_CAND (indices), KAALM_CG_MINDEG (least information column degree of opt, default 2), KAALM_CG_FADING=0, KAALM_CG_TRIALS (max superframes per point, default 300).
#include "dect2/kaalm/ldpc_long.h"
#include "dect2/kaalm/multilevel.h"
#include "dect2/kaalm/ofdm.h"
#include "dect2/kaalm/profile.h"
#include "hf_channel.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace dect2::kaalm;
static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); g_fail++; } } while (0)

namespace {
struct Xs {   // LdpcLong's own generator
    uint64_t s;
    explicit Xs(uint64_t seed) : s(seed * 0x9E3779B97F4A7C15ull + 0x1234567ull) {}
    uint32_t next() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return (uint32_t)(s >> 16); }
};
using Pattern = std::vector<std::vector<int>>;   // mb x nb, 1 = edge (info part only is free; parity part fixed dual diagonal)

// Generic QC-LDPC: kb information columns (the first `punct` of them not sent), mb parity columns with the LdpcLong parity structure.
struct Qc {
    int kb = 0, mb = 0, nb = 0, Z = 0, punct = 0;
    std::vector<std::vector<std::pair<int, int>>> rows;   // (col, shift)
    int nTx() const { return (nb - punct) * Z; }
    int k() const { return kb * Z; }
    size_t edges() const { size_t e = 0; for (auto& r : rows) e += r.size(); return e * Z; }

    static Pattern parityPart(int kb, int mb) {
        Pattern p(mb, std::vector<int>(kb + mb, 0));
        p[0][kb] = p[mb / 2][kb] = p[mb - 1][kb] = 1;
        for (int j = 1; j < mb; j++) p[j - 1][kb + j] = p[j][kb + j] = 1;
        return p;
    }
    // LdpcLong's construction (pattern == nullptr: dv 3/4 per column, lowest degree row first) or a given info pattern; shifts avoid
    // 4-cycles (and 6-cycles when girth6, best effort)
    Qc(int kb_, int mb_, int Z_, uint32_t seed, const Pattern* pat = nullptr, int punct_ = 0, bool girth6 = false)
        : kb(kb_), mb(mb_), nb(kb_ + mb_), Z(Z_), punct(punct_) {
        std::vector<std::vector<int>> sh(mb, std::vector<int>(nb, -1));
        const int mid = mb / 2;
        sh[0][kb] = 1; sh[mid][kb] = 0; sh[mb - 1][kb] = 1;
        for (int j = 1; j < mb; j++) { sh[j - 1][kb + j] = 0; sh[j][kb + j] = 0; }
        auto md = [&](int v) { return ((v % Z) + Z) % Z; };
        auto cyc4 = [&](int r, int c, int s) {
            for (int c2 = 0; c2 < nb; c2++) {
                if (c2 == c || sh[r][c2] < 0) continue;
                for (int r2 = 0; r2 < mb; r2++)
                    if (r2 != r && sh[r2][c] >= 0 && sh[r2][c2] >= 0 && md(s - sh[r][c2] + sh[r2][c2] - sh[r2][c]) == 0) return true;
            }
            return false;
        };
        auto cyc6 = [&](int r, int c, int s) {   // (r,c)-(r2,c)-(r2,c2)-(r3,c2)-(r3,c3)-(r,c3)
            for (int r2 = 0; r2 < mb; r2++) {
                if (r2 == r || sh[r2][c] < 0) continue;
                for (int c2 = 0; c2 < nb; c2++) {
                    if (c2 == c || sh[r2][c2] < 0) continue;
                    for (int r3 = 0; r3 < mb; r3++) {
                        if (r3 == r || r3 == r2 || sh[r3][c2] < 0) continue;
                        for (int c3 = 0; c3 < nb; c3++) {
                            if (c3 == c || c3 == c2 || sh[r3][c3] < 0 || sh[r][c3] < 0) continue;
                            if (md(s - sh[r2][c] + sh[r2][c2] - sh[r3][c2] + sh[r3][c3] - sh[r][c3]) == 0) return true;
                        }
                    }
                }
            }
            return false;
        };
        std::vector<int> deg(mb, 0);
        for (int r = 0; r < mb; r++) for (int c = kb; c < nb; c++) if (sh[r][c] >= 0) deg[r]++;
        Xs rng(seed);
        const int dv = (kb <= 8) ? 4 : 3;
        for (int c = 0; c < kb; c++) {
            if (pat) {
                for (int r = 0; r < mb; r++) {
                    if (!(*pat)[r][c]) continue;
                    int best = (int)(rng.next() % Z);
                    for (int t = 0; t < 200; t++) {
                        const int s = (int)(rng.next() % Z);
                        if (!cyc4(r, c, s)) { best = s; if (!girth6 || t > 150 || !cyc6(r, c, s)) break; }
                    }
                    sh[r][c] = best; deg[r]++;
                }
                continue;
            }
            for (int e = 0; e < dv; e++) {
                std::vector<std::pair<uint32_t, int>> cand;
                for (int r = 0; r < mb; r++)
                    if (sh[r][c] < 0) cand.push_back({(uint32_t)deg[r] * 65536u + (rng.next() & 0xffff), r});
                std::sort(cand.begin(), cand.end());
                bool placed = false;
                const int fr = cand.front().second, fs = (int)(rng.next() % Z);
                for (const auto& pr : cand) {
                    const int r = pr.second;
                    for (int t = 0; t < 64; t++) {
                        const int s = (int)(rng.next() % Z);
                        if (!cyc4(r, c, s)) { sh[r][c] = s; deg[r]++; placed = true; break; }
                    }
                    if (placed) break;
                }
                if (!placed) { sh[fr][c] = fs; deg[fr]++; }
            }
        }
        rows.resize(mb);
        for (int r = 0; r < mb; r++) for (int c = 0; c < nb; c++) if (sh[r][c] >= 0) rows[r].push_back({c, sh[r][c]});
    }
    Pattern pattern() const {
        Pattern p(mb, std::vector<int>(nb, 0));
        for (int r = 0; r < mb; r++) for (auto& e : rows[r]) p[r][e.first] = 1;
        return p;
    }
    // full codeword (nb * Z, punctured columns included), LdpcLong's encoder
    void encode(const uint8_t* info, uint8_t* cw) const {
        std::copy(info, info + k(), cw);
        std::vector<std::vector<uint8_t>> lam(mb, std::vector<uint8_t>(Z, 0)), p(mb, std::vector<uint8_t>(Z, 0));
        for (int r = 0; r < mb; r++)
            for (auto& e : rows[r]) if (e.first < kb) for (int z = 0; z < Z; z++) lam[r][z] ^= info[e.first * Z + (z + e.second) % Z] & 1;
        for (int r = 0; r < mb; r++) for (int z = 0; z < Z; z++) p[0][z] ^= lam[r][z];
        const int mid = mb / 2;
        for (int z = 0; z < Z; z++) p[1][z] = lam[0][z] ^ p[0][(z + 1) % Z];
        for (int r = 1; r + 1 < mb; r++) for (int z = 0; z < Z; z++) p[r + 1][z] = lam[r][z] ^ p[r][z] ^ (r == mid ? p[0][z] : 0);
        for (int j = 0; j < mb; j++) std::copy(p[j].begin(), p[j].end(), cw + (size_t)(kb + j) * Z);
    }
    bool syndromeOk(const uint8_t* cw) const {
        for (int r = 0; r < mb; r++)
            for (int z = 0; z < Z; z++) { int s = 0; for (auto& e : rows[r]) s ^= cw[e.first * Z + (z + e.second) % Z] & 1; if (s) return false; }
        return true;
    }
    // layered decoder: mode 0 = normalised min-sum (alpha), 1 = sum-product (exact box-plus). llr over the full nb * Z (0 for punctured)
    bool decode(std::vector<float>& L, int maxIter, float alpha, int mode, std::vector<uint8_t>& hd) const {
        const int N = nb * Z;
        std::vector<std::vector<float>> c2v(mb);
        for (int r = 0; r < mb; r++) c2v[r].assign(rows[r].size() * (size_t)Z, 0.f);
        hd.resize(N);
        auto check = [&]() { for (int i = 0; i < N; i++) hd[i] = L[i] < 0; return syndromeOk(hd.data()); };
        if (check()) return true;
        float t[64], f[64], b[64]; int idx[64];
        for (int it = 0; it < maxIter; it++) {
            for (int r = 0; r < mb; r++) {
                const auto& ents = rows[r];
                const int D = (int)ents.size();
                for (int z = 0; z < Z; z++) {
                    for (int e = 0; e < D; e++) { int q = z + ents[e].second; if (q >= Z) q -= Z; idx[e] = ents[e].first * Z + q; t[e] = L[idx[e]] - c2v[r][e * Z + z]; }
                    if (mode == 0) {
                        float m1 = 1e30f, m2 = 1e30f; int im = -1, sg = 0;
                        for (int e = 0; e < D; e++) { const float a = std::fabs(t[e]); if (t[e] < 0) sg ^= 1; if (a < m1) { m2 = m1; m1 = a; im = e; } else if (a < m2) m2 = a; }
                        for (int e = 0; e < D; e++) { const float mag = alpha * (e == im ? m2 : m1); const float nv = (sg ^ (t[e] < 0)) ? -mag : mag; c2v[r][e * Z + z] = nv; L[idx[e]] = t[e] + nv; }
                    } else {
                        auto bp = [](float x, float y) {   // box-plus, exact
                            const float s = (x < 0) != (y < 0) ? -1.f : 1.f;
                            const float ax = std::fabs(x), ay = std::fabs(y);
                            return s * std::min(ax, ay) + std::log1p(std::exp(-std::fabs(x + y))) - std::log1p(std::exp(-std::fabs(x - y)));
                        };
                        f[0] = t[0]; for (int e = 1; e < D; e++) f[e] = bp(f[e - 1], t[e]);
                        b[D - 1] = t[D - 1]; for (int e = D - 2; e >= 0; e--) b[e] = bp(b[e + 1], t[e]);
                        for (int e = 0; e < D; e++) {
                            float nv = e == 0 ? b[1] : e == D - 1 ? f[D - 2] : bp(f[e - 1], b[e + 1]);
                            nv = std::max(-30.f, std::min(30.f, nv));
                            c2v[r][e * Z + z] = nv; L[idx[e]] = t[e] + nv;
                        }
                    }
                }
            }
            if (check()) return true;
        }
        return false;
    }
};

// ---- protograph EXIT (Gaussian approximation, BIAWGN) ---------------------------------------------------------------------------
double Jf(double s) {
    if (s <= 0) return 0;
    if (s <= 1.6363) return -0.0421061 * s * s * s + 0.209252 * s * s - 0.00640081 * s;
    if (s < 10) return 1 - std::exp(0.00181491 * s * s * s - 0.142675 * s * s - 0.0822054 * s + 0.0549608);
    return 1;
}
double Jinv(double I) {
    I = std::min(std::max(I, 0.0), 1 - 1e-12);
    if (I <= 0.3646) return 1.09542 * I * I + 0.214217 * I + 2.33727 * std::sqrt(I);
    return -0.706692 * std::log(0.386013 * (1 - I)) + 1.75017 * I;
}
bool pexitConverges(const Pattern& B, int punct, double esn0Db) {
    const int mb = (int)B.size(), nb = (int)B[0].size();
    const double sch2 = 8 * std::pow(10, esn0Db / 10);   // LLR variance of BPSK at Es/N0
    std::vector<std::vector<double>> Ic(mb, std::vector<double>(nb, 0)), Iv(mb, std::vector<double>(nb, 0));
    for (int it = 0; it < 400; it++) {
        for (int j = 0; j < nb; j++) {
            const double ch = j < punct ? 0 : sch2;
            double tot = ch; for (int i = 0; i < mb; i++) if (B[i][j]) { const double x = Jinv(Ic[i][j]); tot += x * x; }
            for (int i = 0; i < mb; i++) if (B[i][j]) { const double x = Jinv(Ic[i][j]); Iv[i][j] = Jf(std::sqrt(std::max(0.0, tot - x * x))); }
        }
        for (int i = 0; i < mb; i++) {
            double tot = 0; for (int j = 0; j < nb; j++) if (B[i][j]) { const double x = Jinv(1 - Iv[i][j]); tot += x * x; }
            for (int j = 0; j < nb; j++) if (B[i][j]) { const double x = Jinv(1 - Iv[i][j]); Ic[i][j] = 1 - Jf(std::sqrt(std::max(0.0, tot - x * x))); }
        }
        bool done = true;
        for (int j = 0; j < nb && done; j++) {
            double tot = j < punct ? 0 : sch2; for (int i = 0; i < mb; i++) if (B[i][j]) { const double x = Jinv(Ic[i][j]); tot += x * x; }
            if (Jf(std::sqrt(tot)) < 0.999999) done = false;
        }
        if (done) return true;
    }
    return false;
}
double pexitThreshold(const Pattern& B, int punct) {
    double lo = -6, hi = 12;
    if (!pexitConverges(B, punct, hi)) return 99;
    while (hi - lo > 0.01) { const double m = (lo + hi) / 2; (pexitConverges(B, punct, m) ? hi : lo) = m; }
    return hi;
}
int edgeCount(const Pattern& B) { int e = 0; for (auto& r : B) for (int v : r) e += v; return e; }
// hill climb on the information part (column degree >= 2, at most edgeCap edges); the parity part stays the dual diagonal
Pattern optimise(Pattern B, int kb, int punct, int edgeCap, double* thr, int minDeg = 2) {
    const int mb = (int)B.size();
    double best = pexitThreshold(B, punct);
    kaalmtest::Rng rng(77);
    for (int it = 0; it < 3000; it++) {
        Pattern C = B;
        const int r = (int)(rng.next() % mb), c = (int)(rng.next() % kb);
        if (rng.next() & 1) C[r][c] ^= 1;
        else {   // move an edge within a column
            const int r2 = (int)(rng.next() % mb);
            if (C[r][c] == C[r2][c]) continue;
            std::swap(C[r][c], C[r2][c]);
        }
        int dcol = 0; for (int i = 0; i < mb; i++) dcol += C[i][c];
        if (dcol < (c < punct ? 2 : minDeg) || edgeCount(C) > edgeCap) continue;
        const double t = pexitThreshold(C, punct);
        if (t <= best) { best = t; B = C; }
    }
    *thr = best;
    return B;
}

// ---- channel simulation on a profile's real cell grid ---------------------------------------------------------------------------
struct Cand { std::string name; int nmax = 3072; int alpha100 = 80; int iters = 40; int mode = 0; int which = 0; /*0 replica 1 opt 2 opt-p2*/ };

struct Setup {
    const BroadcastProfile* p = nullptr;
    int a = 1, kb = 12;
    size_t bitsAvail = 0;
    std::vector<OfdmLayout::Cell> cells;   // of slot 0, in code order
};

struct Result { double awgn = NAN, fading = NAN, usPerInfoBit = 0, itersAvg = 0; int codewords = 0, n = 0; double edges = 0; };

double levelErrorRate(const Setup& S, const std::vector<Qc>& codes, const Cand& cd, double snrDb, bool fading, int maxTrials, double* us,
                      double* iters) {
    const int bpc = 2 * S.a;
    const float nv = (float)std::pow(10, -snrDb / 10);   // complex noise variance, unit symbol power
    kaalmtest::Rng rng(1000 + (uint64_t)std::lround(snrDb * 100) + (fading ? 7 : 0));
    int errs = 0, trials = 0;
    double tDec = 0, bits = 0, itSum = 0, cwSum = 0;
    for (; trials < maxTrials && errs < 15; trials++) {
        // fading grid: two paths, 1 ms apart, Gaussian Doppler (2 sigma = 0.5 Hz), sum of sinusoids per path
        double fr[2][16], ph[2][16];
        for (int q = 0; q < 2; q++) for (int m = 0; m < 16; m++) { fr[q][m] = 0.25 * rng.gauss(); ph[q][m] = 2 * M_PI * rng.uni(); }
        auto gain = [&](int sym, int car) {
            if (!fading) return cf(1, 0);
            const double t = sym * 0.048;
            std::complex<double> g[2];
            for (int q = 0; q < 2; q++) { g[q] = 0; for (int m = 0; m < 16; m++) g[q] += std::polar(1.0, 2 * M_PI * fr[q][m] * t + ph[q][m]); g[q] /= 4.0; }
            const std::complex<double> h = (g[0] + g[1] * std::polar(1.0, -2 * M_PI * car * 23.4375 * 0.001)) / std::sqrt(2.0);
            return cf((float)h.real(), (float)h.imag());
        };
        // all codewords of the level, laid out like MultilevelMapper (consecutive, zero filler after)
        std::vector<uint8_t> lvl(S.bitsAvail, 0);
        std::vector<std::vector<uint8_t>> info(codes.size());
        size_t pos = 0;
        for (size_t c = 0; c < codes.size(); c++) {
            const Qc& q = codes[c];
            info[c].resize(q.k());
            for (auto& b : info[c]) b = rng.next() & 1;
            std::vector<uint8_t> cw(q.nb * q.Z);
            q.encode(info[c].data(), cw.data());
            for (int i = q.punct * q.Z; i < q.nb * q.Z; i++) lvl[pos++] = cw[i];
        }
        std::vector<uint8_t> white(S.bitsAvail);
        for (auto& b : white) b = rng.next() & 1;
        std::vector<float> llr(S.bitsAvail);
        for (size_t ci = 0; ci * bpc < S.bitsAvail; ci++) {
            uint8_t bb[6];
            for (int k = 0; k < bpc; k++) bb[k] = lvl[ci * bpc + k] ^ white[ci * bpc + k];
            const cf h = gain(S.cells[ci].sym, S.cells[ci].car);
            const cf x = qamMap(bb, bpc);
            const float sd = std::sqrt(nv / 2);
            const cf y = h * x + cf((float)rng.gauss() * sd, (float)rng.gauss() * sd);
            const float h2 = std::max(1e-6f, std::norm(h));
            float l[6];
            qamDemap(y / h, nv / h2, bpc, l);
            for (int k = 0; k < bpc; k++) llr[ci * bpc + k] = white[ci * bpc + k] ? -l[k] : l[k];
        }
        bool bad = false;
        pos = 0;
        for (size_t c = 0; c < codes.size(); c++) {
            const Qc& q = codes[c];
            std::vector<float> L(q.nb * q.Z, 0.f);
            for (int i = q.punct * q.Z; i < q.nb * q.Z; i++) L[i] = llr[pos++];
            std::vector<uint8_t> hd;
            const auto t0 = std::chrono::steady_clock::now();
            const bool ok = q.decode(L, cd.iters, cd.alpha100 / 100.f, cd.mode, hd);
            tDec += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
            bits += q.k(); cwSum++;
            if (!ok || !std::equal(info[c].begin(), info[c].end(), hd.begin())) bad = true;
        }
        if (bad) errs++;
    }
    if (us) *us = tDec / bits;
    (void)iters; (void)itSum; (void)cwSum;
    return (double)errs / trials;
}

// lowest SNR (0.1 dB, log-interpolated) where the level error rate is <= 5 %
double threshold(const Setup& S, const std::vector<Qc>& codes, const Cand& cd, bool fading, double start, int maxTrials, double* us) {
    double s = start, step = 1.0;
    double e = levelErrorRate(S, codes, cd, s, fading, maxTrials, nullptr, nullptr);
    while (e <= 0.05) { s -= step; e = levelErrorRate(S, codes, cd, s, fading, maxTrials, nullptr, nullptr); }
    while (e > 0.05) { s += step; e = levelErrorRate(S, codes, cd, s, fading, maxTrials, us, nullptr); if (s > start + 30) return NAN; }
    // now s passes, s - step fails: refine on a 0.1 dB grid
    double hiS = s;
    for (double x = s - 0.1; x > s - step + 0.05; x -= 0.1) {
        double u = 0;
        if (levelErrorRate(S, codes, cd, x, fading, maxTrials, &u, nullptr) <= 0.05) { hiS = x; *us = u; } else break;
    }
    return hiS;
}

std::vector<Qc> buildCodes(const Setup& S, const Cand& cd, const Pattern* opt, const Pattern* optP) {
    const int punct = cd.which == 2 ? 2 : 0;
    const int kb = S.kb + 0, mb = 24 - S.kb + punct;   // sent columns stay 24: rate kb / 24
    const int c = (int)((S.bitsAvail + cd.nmax - 1) / cd.nmax);
    const int Z = (int)(S.bitsAvail / (24 * (size_t)c));
    std::vector<Qc> v;
    const Qc q = cd.which == 0 ? Qc(kb, mb, Z, 0xC0FFEEu) : Qc(kb, mb, Z, 0xC0FFEEu, cd.which == 2 ? optP : opt, punct, true);
    for (int i = 0; i < c; i++) v.push_back(q);
    return v;
}

std::vector<int> envList(const char* name, std::vector<int> def) {
    const char* e = std::getenv(name);
    if (!e) return def;
    std::vector<int> v;
    for (const char* c = e; *c;) { v.push_back(std::atoi(c)); while (*c && *c != ',') c++; if (*c == ',') c++; }
    return v;
}

void selfCheck() {
    // the replica is LdpcLong
    for (int kb : {12, 14, 18}) {
        const int Z = 128;
        LdpcLong ref(kb, Z, 0xC0FFEEu);
        Qc rep(kb, 24 - kb, Z, 0xC0FFEEu);
        std::vector<uint8_t> info(kb * Z), a(24 * Z), b(24 * Z);
        kaalmtest::Rng r(kb);
        for (auto& x : info) x = r.next() & 1;
        ref.encode(info.data(), a.data());
        rep.encode(info.data(), b.data());
        CHECK(a == b && rep.syndromeOk(b.data()), "replica kb %d differs from LdpcLong", kb);
    }
    // a generic code (punctured, girth 6 shifts, long) encodes to a zero syndrome and decodes noiseless
    Pattern P = Qc::parityPart(18, 8);
    for (int c = 0; c < 18; c++) for (int r = 0; r < 8; r++) P[r][c] = (c < 2) ? (r % 2 == c) : ((r + c) % 8 < 3);   // a row holds at most one punctured column
    Qc g(18, 8, 512, 5, &P, 2, true);
    std::vector<uint8_t> info(g.k()), cw(g.nb * g.Z), hd;
    kaalmtest::Rng r(9);
    for (auto& x : info) x = r.next() & 1;
    g.encode(info.data(), cw.data());
    CHECK(g.syndromeOk(cw.data()), "generic code syndrome");
    std::vector<float> L(cw.size());
    for (size_t i = 0; i < cw.size(); i++) L[i] = (int)i < g.punct * g.Z ? 0.f : (cw[i] ? -4.f : 4.f);
    CHECK(g.decode(L, 20, 0.8f, 0, hd) && std::equal(info.begin(), info.end(), hd.begin()), "generic code noiseless decode");
    printf("self check: replica == LdpcLong, generic code ok\n");
}

void measure() {
    const std::vector<int> profs = envList("KAALM_CG_PROF", {30, 31, 13, 22});
    const bool fadingToo = !(std::getenv("KAALM_CG_FADING") && std::atoi(std::getenv("KAALM_CG_FADING")) == 0);
    const int maxTrials = envList("KAALM_CG_TRIALS", {300})[0];
    const std::vector<Cand> all = {
        {"base", 3072, 80, 40, 0, 0},  {"dec-nms", 3072, 75, 100, 0, 0}, {"dec-bp", 3072, 0, 50, 1, 0},
        {"long6k", 6144, 80, 40, 0, 0}, {"long12k", 12288, 80, 40, 0, 0}, {"opt", 3072, 75, 50, 0, 1},
        {"opt-p2", 3072, 75, 50, 0, 2}, {"opt-long12k", 12288, 75, 50, 0, 1},
    };
    std::vector<int> ci = envList("KAALM_CG_CAND", {});
    if (ci.empty()) for (size_t i = 0; i < all.size(); i++) ci.push_back((int)i);
    printf("%-28s %-12s %6s %5s %8s | %7s %7s | %6s %6s | %7s %5s\n", "profile", "cand", "n", "cw", "PEXIT", "AWGN", "fading", "dA", "dF", "us/bit", "CPUx");
    for (int id : profs) {
        Setup S;
        S.p = &profileById((ProfileId)id);
        const ProfileBudget b = computeBudget(*S.p);
        const LevelPlan& lp = b.slots[0].levels[0];
        S.a = lp.axisBits; S.kb = lp.kb; S.bitsAvail = lp.bitsAvail;
        const OfdmLayout lay(ofdmConfigFor(*S.p));
        const std::vector<uint8_t> so = slotOfCells(b.dataCells, S.p->slots);
        for (size_t j = 0; j < so.size(); j++) if (so[j] == 0) S.cells.push_back(lay.cells()[j]);
        // the protographs: baseline (the replica's pattern), optimised (edge cap +25 %), optimised with 2 punctured columns
        const Qc rep(S.kb, 24 - S.kb, 64, 0xC0FFEEu);
        const Pattern base = rep.pattern();
        const int cap = edgeCount(base) * 5 / 4;
        double tb = pexitThreshold(base, 0), to = 0, tp = 0;
        const int minDeg = envList("KAALM_CG_MINDEG", {2})[0];   // 3: no degree-2 information columns (the parity chain is degree 2 already)
        const Pattern opt = optimise(base, S.kb, 0, cap, &to, minDeg);
        Pattern bp = Qc::parityPart(S.kb, 24 - S.kb + 2);
        for (int c = 0; c < S.kb; c++) for (int r = 0; r < (int)bp.size(); r++) bp[r][c] = c < 2 ? (r % 2 == c) : ((r * 7 + c * 3) % (int)bp.size() < 3);
        const Pattern optP = optimise(bp, S.kb, 2, edgeCount(base) * 3 / 2, &tp, minDeg);
        std::string dd;
        for (int c = 0; c < S.kb; c++) { int d = 0; for (auto& r : opt) d += r[c]; dd += std::to_string(d); }
        printf("# %s: a=%d kb=%d level %zu bits; PEXIT BIAWGN threshold base %.2f, opt %.2f (%d edges vs %d), opt-p2 %.2f (%d edges); opt info degrees %s\n", S.p->name,
               S.a, S.kb, S.bitsAvail, tb, to, edgeCount(opt), edgeCount(base), tp, edgeCount(optP), dd.c_str());
        fflush(stdout);
        double ref[2] = {NAN, NAN}, refUs = 0;
        const double start = S.a == 3 ? 16 : S.a == 2 ? 9 : 5;
        for (int k : ci) {
            const Cand& cd = all[k];
            const std::vector<Qc> codes = buildCodes(S, cd, &opt, &optP);
            double us = 0, usF = 0;
            const double ta = threshold(S, codes, cd, false, start, maxTrials, &us);
            const double tf = fadingToo ? threshold(S, codes, cd, true, start + 4, maxTrials, &usF) : NAN;
            if (k == 0) { ref[0] = ta; ref[1] = tf; refUs = us; }
            const double pex = cd.which == 0 ? tb : cd.which == 1 ? to : tp;
            printf("%-28s %-12s %6d %5zu %8.2f | %7.1f %7.1f | %6.1f %6.1f | %7.3f %5.2f\n", S.p->name, cd.name.c_str(), codes[0].nTx(), codes.size(), pex,
                   ta, tf, ref[0] - ta, ref[1] - tf, us, refUs > 0 ? us / refUs : 0);
            fflush(stdout);
        }
    }
}
// KAALM_CG_TABLE=1: the rows of core/src/kaalm/ldpc_strong.inc, one per information block column count: for every information column the
// block rows it has an edge in, as a bit mask (bit r = row r). Columns of degree 3 and more, at most 25 % more edges than the first family.
void printTables() {
    for (int kb = 8; kb <= 21; kb++) {
        const Pattern base = Qc(kb, 24 - kb, 64, 0xC0FFEEu).pattern();
        double t = 0;
        const Pattern o = optimise(base, kb, 0, edgeCount(base) * 5 / 4, &t, 3);
        printf("{%d, {", kb);
        for (int c = 0; c < kb; c++) { unsigned m = 0; for (size_t r = 0; r < o.size(); r++) m |= (unsigned)o[r][c] << r; printf("%s0x%x", c ? ", " : "", m); }
        printf("}},   // PEXIT threshold %.2f dB (first family %.2f), %d edges (%d)\n", t, pexitThreshold(base, 0), edgeCount(o), edgeCount(base));
        fflush(stdout);
    }
}
}  // namespace

int main() {
    if (std::getenv("KAALM_CG_TABLE")) { printTables(); return 0; }
    selfCheck();
    if (std::getenv("KAALM_CODEGAIN")) measure();
    printf(g_fail ? "FAILED (%d)\n" : "ok\n", g_fail);
    return g_fail ? 1 : 0;
}
