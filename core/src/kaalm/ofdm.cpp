// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#include <cstdlib>
#include <string>
#include "channel_fit.h"
#include "dect2/common/per_thread.h"
#include "dect2/kaalm/ofdm.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <tuple>
#include <numeric>
#include <stdexcept>

namespace dect2::kaalm {

namespace {

constexpr double kPi = 3.14159265358979323846;

uint32_t hash32(uint32_t a, uint32_t b, uint32_t c) {
    uint64_t x = ((uint64_t)a << 32) ^ ((uint64_t)b * 0x9E3779B97F4A7C15ull) ^ ((uint64_t)c * 0xBF58476D1CE4E5B9ull);
    x ^= x >> 30; x *= 0xBF58476D1CE4E5B9ull;
    x ^= x >> 27; x *= 0x94D049BB133111EBull;
    x ^= x >> 31;
    return (uint32_t)(x >> 16);
}

// Per-size tables: the bit-reversal permutation, and for each radix-4 pass of leg length h its twiddles laid out at offset h:
// w1 = exp(-j pi k / 2h), w2 = w1^2, w3 = w1^3, k < h, so each pass reads them contiguously.
struct FftPlan {
    int lg = 0;
    std::vector<uint32_t> rev;
    // Tables of re, im of w1, w2, w3, each starting 2 KB (and a multiple of the way size) after the one before: the four legs of a large pass
    // already share their cache sets, tables on the same sets too would evict them.
    std::vector<float> w;
    size_t stride = 0;
    float* table(int m, size_t h) { return &w[(size_t)m * stride + h]; }
    const float* table(int m, size_t h) const { return &w[(size_t)m * stride + h]; }
};

const FftPlan& fftPlan(size_t n) {
    std::map<size_t, FftPlan>& cache = perThread<std::map<size_t, FftPlan>, struct FftPlans>();
    auto it = cache.find(n);
    if (it != cache.end()) return it->second;
    FftPlan p;
    while (((size_t)1 << p.lg) < n) p.lg++;
    p.rev.resize(n);
    for (size_t i = 1; i < n; i++) p.rev[i] = (p.rev[i >> 1] >> 1) | ((i & 1) ? (uint32_t)(n >> 1) : 0u);
    p.stride = n / 2 + 512;
    p.w.resize(6 * p.stride);
    for (size_t h = (p.lg & 1) ? 8 : 4; 4 * h <= n; h <<= 2)
        for (size_t k = 0; k < h; k++)
            for (int m = 0; m < 3; m++) {
                const double ph = kPi * (double)((size_t)(m + 1) * k) / (double)(2 * h);
                p.table(2 * m, h)[k] = (float)std::cos(ph);
                p.table(2 * m + 1, h)[k] = (float)-std::sin(ph);
            }
    return cache.emplace(n, std::move(p)).first->second;
}

constexpr int kB = 4;   // blocks done side by side in the short end passes, so those vectorise too
struct Lanes { float r[kB], i[kB]; };

// The short pass next to the bit-reversed side: transforms of R = 4 or 8 neighbouring samples, kB blocks at a time. Inv: conjugate twiddles.
// Dit: bit-reversed in, natural out; otherwise natural in, bit-reversed out.
template <int R, bool Inv, bool Dit>
void shortPass(float* x, size_t n) {
    constexpr float sg = Inv ? -1.f : 1.f, q = 0.70710678118654752f;
    const size_t blocks = n / R;
    for (size_t b0 = 0; b0 < blocks; b0 += kB) {
        const int nb = (int)std::min<size_t>(kB, blocks - b0);
        Lanes v[R] = {};
        float* y = x + 2 * R * b0;
        for (int m = 0; m < R; m++)
            for (int l = 0; l < nb; l++) { v[m].r[l] = y[2 * (R * l + m)]; v[m].i[l] = y[2 * (R * l + m) + 1]; }
        auto bf = [](Lanes& a, Lanes& b) {   // (a, b) -> (a + b, a - b)
            for (int l = 0; l < kB; l++) {
                const float ar = a.r[l], ai = a.i[l], br = b.r[l], bi = b.i[l];
                a.r[l] = ar + br; a.i[l] = ai + bi; b.r[l] = ar - br; b.i[l] = ai - bi;
            }
        };
        auto mj = [](Lanes& a) {   // times -j (forward) or +j
            for (int l = 0; l < kB; l++) { const float ar = a.r[l]; a.r[l] = sg * a.i[l]; a.i[l] = -sg * ar; }
        };
        auto w8 = [](Lanes& a) {   // times exp(-+ j pi / 4)
            for (int l = 0; l < kB; l++) { const float ar = a.r[l], ai = a.i[l]; a.r[l] = q * (ar + sg * ai); a.i[l] = q * (ai - sg * ar); }
        };
        if constexpr (Dit) {
            for (int m = 0; m < R; m += 2) bf(v[m], v[m + 1]);
            for (int m = 0; m < R; m += 4) { mj(v[m + 3]); bf(v[m], v[m + 2]); bf(v[m + 1], v[m + 3]); }
            if constexpr (R == 8) { w8(v[5]); mj(v[6]); w8(v[7]); mj(v[7]); for (int m = 0; m < 4; m++) bf(v[m], v[m + 4]); }
        } else {
            if constexpr (R == 8) { for (int m = 0; m < 4; m++) bf(v[m], v[m + 4]); w8(v[5]); mj(v[6]); w8(v[7]); mj(v[7]); }
            for (int m = 0; m < R; m += 4) { bf(v[m], v[m + 2]); bf(v[m + 1], v[m + 3]); mj(v[m + 3]); }
            for (int m = 0; m < R; m += 2) bf(v[m], v[m + 1]);
        }
        for (int m = 0; m < R; m++)
            for (int l = 0; l < nb; l++) { y[2 * (R * l + m)] = v[m].r[l]; y[2 * (R * l + m) + 1] = v[m].i[l]; }
    }
}

#if defined(_MSC_VER) && !defined(__clang__)
#define KAALM_NOINLINE __declspec(noinline)
#else
#define KAALM_NOINLINE __attribute__((noinline))
#endif

// The butterflies of a radix-4 pass over four legs of h samples (two radix-2 stages with 3 complex multiplies). The legs and tables are
// restrict parameters of their own function: only then does the compiler know they do not overlap, and vectorises the loop (inlined, that is lost again).
template <bool Inv, bool Dit>
KAALM_NOINLINE void legs4(float* __restrict x0, float* __restrict x1, float* __restrict x2, float* __restrict x3, const float* __restrict w1r,
           const float* __restrict w1i, const float* __restrict w2r, const float* __restrict w2i, const float* __restrict w3r,
           const float* __restrict w3i, size_t h) {
    constexpr float sg = Inv ? -1.f : 1.f;
    for (size_t k = 0; k < h; k++) {
        const float ar = w2r[k], ai = sg * w2i[k], br = w1r[k], bi = sg * w1i[k], cr = w3r[k], ci = sg * w3i[k];
        const float a0r = x0[2 * k], a0i = x0[2 * k + 1], a1r = x1[2 * k], a1i = x1[2 * k + 1];
        const float a2r = x2[2 * k], a2i = x2[2 * k + 1], a3r = x3[2 * k], a3i = x3[2 * k + 1];
        if constexpr (Dit) {
            const float p1r = a1r * ar - a1i * ai, p1i = a1r * ai + a1i * ar;
            const float p2r = a2r * br - a2i * bi, p2i = a2r * bi + a2i * br;
            const float p3r = a3r * cr - a3i * ci, p3i = a3r * ci + a3i * cr;
            const float b0r = a0r + p1r, b0i = a0i + p1i, b1r = a0r - p1r, b1i = a0i - p1i;
            const float u2r = p2r + p3r, u2i = p2i + p3i, u3r = sg * (p2i - p3i), u3i = sg * (p3r - p2r);   // u3 = -+j (p2 - p3)
            x0[2 * k] = b0r + u2r; x0[2 * k + 1] = b0i + u2i; x1[2 * k] = b1r + u3r; x1[2 * k + 1] = b1i + u3i;
            x2[2 * k] = b0r - u2r; x2[2 * k + 1] = b0i - u2i; x3[2 * k] = b1r - u3r; x3[2 * k + 1] = b1i - u3i;
        } else {
            const float b0r = a0r + a2r, b0i = a0i + a2i, d2r = a0r - a2r, d2i = a0i - a2i;
            const float b1r = a1r + a3r, b1i = a1i + a3i, d3r = sg * (a1i - a3i), d3i = sg * (a3r - a1r);   // d3 = -+j (a1 - a3)
            const float e1r = b0r - b1r, e1i = b0i - b1i, e2r = d2r + d3r, e2i = d2i + d3i, e3r = d2r - d3r, e3i = d2i - d3i;
            x0[2 * k] = b0r + b1r; x0[2 * k + 1] = b0i + b1i;
            x1[2 * k] = e1r * ar - e1i * ai; x1[2 * k + 1] = e1r * ai + e1i * ar;
            x2[2 * k] = e2r * br - e2i * bi; x2[2 * k + 1] = e2r * bi + e2i * br;
            x3[2 * k] = e3r * cr - e3i * ci; x3[2 * k + 1] = e3r * ci + e3i * cr;
        }
    }
}

template <bool Inv, bool Dit>
void pass4(float* x, size_t n, size_t h, const FftPlan& p) {
    for (size_t i = 0; i < n; i += 4 * h) {
        float* y = x + 2 * i;
        legs4<Inv, Dit>(y, y + 2 * h, y + 4 * h, y + 6 * h, p.table(0, h), p.table(1, h), p.table(2, h), p.table(3, h),
                        p.table(4, h), p.table(5, h), h);
    }
}

// The small passes run block by block, each block (at most 32 KB) staying in the first-level cache through all of them.
size_t cacheBlock(size_t n) { while (n > 4096) n >>= 2; return n; }

// ditBr: bit-reversed input -> natural output; difBr: natural input -> bit-reversed output. A forward difBr then an inverse ditBr
// needs no reordering at all. Neither scales.
template <bool Inv>
void ditBr(std::vector<cf>& a) {
    const size_t n = a.size();
    const FftPlan& p = fftPlan(n);
    float* x = reinterpret_cast<float*>(a.data());
    if (n == 2) { const cf u = a[0], v = a[1]; a[0] = u + v; a[1] = u - v; return; }
    const size_t B = cacheBlock(n);
    for (size_t i = 0; i < n; i += B) {
        if (p.lg & 1) shortPass<8, Inv, true>(x + 2 * i, B); else shortPass<4, Inv, true>(x + 2 * i, B);
        for (size_t h = (p.lg & 1) ? 8 : 4; h < B; h <<= 2) pass4<Inv, true>(x + 2 * i, B, h, p);
    }
    for (size_t h = B; h < n; h <<= 2) pass4<Inv, true>(x, n, h, p);
}

void difBr(std::vector<cf>& a) {   // forward, n >= 4
    const size_t n = a.size(), h0 = (fftPlan(n).lg & 1) ? 8 : 4;
    const FftPlan& p = fftPlan(n);
    float* x = reinterpret_cast<float*>(a.data());
    const size_t B = cacheBlock(n);
    for (size_t h = n / 4; h >= B; h >>= 2) pass4<false, false>(x, n, h, p);
    for (size_t i = 0; i < n; i += B) {
        for (size_t h = B / 4; h >= h0; h >>= 2) pass4<false, false>(x + 2 * i, B, h, p);
        if (h0 == 8) shortPass<8, false, false>(x + 2 * i, B); else shortPass<4, false, false>(x + 2 * i, B);
    }
}

// The modulator's transforms: spectra stay in bit-reversed order (bin b at index rev[b]), time samples in natural order.
void toTimeBr(std::vector<cf>& a) { ditBr<true>(a); }
void toFreqBr(std::vector<cf>& a) { difBr(a); }

// Largest |b + mu d|^2 for four steps mu, kept in lanes so it vectorises (a maximum does not depend on the order).
void stepPeaks(const std::vector<cf>& body, const std::vector<cf>& dx, const float (&mus)[4], float (&pk)[4]) {
    constexpr size_t L = 8;
    const float *b = reinterpret_cast<const float*>(body.data()), *d = reinterpret_cast<const float*>(dx.data());
    float m[4][L] = {};
    for (size_t n = 0; n + L <= body.size(); n += L)
        for (int s = 0; s < 4; s++)
            for (size_t l = 0; l < L; l++) {
                const float re = b[2 * (n + l)] + mus[s] * d[2 * (n + l)], im = b[2 * (n + l) + 1] + mus[s] * d[2 * (n + l) + 1];
                const float q = re * re + im * im;
                m[s][l] = m[s][l] < q ? q : m[s][l];
            }
    for (int s = 0; s < 4; s++) pk[s] = *std::max_element(m[s], m[s] + L);
}

}  // namespace

void fft(std::vector<cf>& a, bool inverse) {
    const size_t n = a.size();
    if (n < 2) return;
    if (n & (n - 1)) throw std::invalid_argument("kaalm::fft: size must be a power of two");
    const FftPlan& p = fftPlan(n);
    for (size_t i = 0; i < n; i++)
        if (i < p.rev[i]) std::swap(a[i], a[p.rev[i]]);
    if (inverse) ditBr<true>(a); else ditBr<false>(a);   // the inverse uses the conjugate twiddles
}

std::vector<cf> analyticSignal(const float* x, size_t n) {
    size_t m = 2;
    while (m < n) m <<= 1;
    std::vector<cf> a(m, cf(0, 0));
    for (size_t i = 0; i < n; i++) a[i] = cf(x[i], 0);
    fft(a, false);
    for (size_t k = 1; k < m / 2; k++) a[k] *= 2.f;
    for (size_t k = m / 2 + 1; k < m; k++) a[k] = cf(0, 0);
    fft(a, true);
    const float s = 1.f / (float)m;
    std::vector<cf> z(n);
    for (size_t i = 0; i < n; i++) z[i] = a[i] * s;
    return z;
}

// ---- QAM ------------------------------------------------------------------------------------------------------------

namespace {
float axisLevel(const uint8_t* bits, int m) {
    unsigned g = 0;
    for (int b = 0; b < m; b++) g = (g << 1) | (bits[b] & 1);
    unsigned i = g;
    for (unsigned sh = 1; sh < (unsigned)m; sh <<= 1) i ^= i >> sh;   // Gray -> binary
    return (float)(2 * (int)i - ((1 << m) - 1));
}
float qamNorm(int m) { const float M = (float)(1 << m); return 1.f / std::sqrt(2.f * (M * M - 1.f) / 3.f); }
float shapedLevel(int i) { return i < 4 ? -kShapedLevels[3 - i] : kShapedLevels[i - 4]; }   // i = 0 .. 7, ascending

// The outermost level of an axis.
float outerLevel(int bitsPerCell, bool shaped) { const int m = bitsPerCell / 2; return shaped && m == 3 ? kShapedLevels[3] : (float)((1 << m) - 1) * qamNorm(m); }

// The constellation level of one axis nearest to a received value.
class NearestLevel {
public:
    NearestLevel(int bitsPerCell, bool shaped)
        : shaped_(shaped && bitsPerCell == 6), side_(1 << (bitsPerCell / 2)), step_(std::sqrt(6.f / (float)(side_ * side_ - 1))), mid_(0.5f * (float)(side_ - 1)) {}
    float operator()(float v) const {
        if (!shaped_) return (std::clamp(std::round(v / step_ + mid_), 0.f, (float)(side_ - 1)) - mid_) * step_;
        const float a = std::fabs(v);
        int i = 0;
        while (i < 3 && a > 0.5f * (kShapedLevels[i] + kShapedLevels[i + 1])) i++;
        return std::copysign(kShapedLevels[i], v);
    }
private:
    bool shaped_;
    int side_;
    float step_, mid_;
};

// The constellation point of code cell j nearest to a received value.
class NearestPoint {
public:
    explicit NearestPoint(const OfdmLayout& L) : L_(L), normal_(L.cfg().bitsPerCell, L.cfg().shaped64), robust_(L.cfg().robustBits, false) {}
    cf operator()(size_t j, cf x) const {
        const bool robust = L_.isRobust(j);
        if (L_.cfg().rings64 && !robust) return ringNearest(x);
        const NearestLevel& n = robust ? robust_ : normal_;
        return cf(n(x.real()), n(x.imag()));
    }
private:
    const OfdmLayout& L_;
    NearestLevel normal_, robust_;
};
}  // namespace

namespace {
// The ring points by label, and those of the first quadrant.
struct RingTable {
    alignas(32) float re[64], im[64];
    alignas(32) float qre[16], qim[16];
    RingTable() {
        for (int ring = 0; ring < 4; ring++)
            for (int i = 0; i < 16; i++) {
                const float a = kRingAngles[ring][0], b = kRingAngles[ring][1];
                const float first[4] = {a, b, 90.f - b, 90.f - a};
                const double th = (first[i % 4] + 90.0 * (i / 4)) * 3.14159265358979323846 / 180.0;
                const int lab = (i ^ (i >> 1)) << 2 | (ring ^ (ring >> 1));
                re[lab] = (float)(kRingRadii[ring] * std::cos(th));
                im[lab] = (float)(kRingRadii[ring] * std::sin(th));
                if (i < 4) { qre[ring * 4 + i] = re[lab]; qim[ring * 4 + i] = im[lab]; }
            }
    }
};
const RingTable& ringTable() { static const RingTable t; return t; }
}  // namespace

cf ringMap(const uint8_t* bits) {
    unsigned lab = 0;
    for (int b = 0; b < 6; b++) lab = lab << 1 | (bits[b] & 1);
    return cf(ringTable().re[lab], ringTable().im[lab]);
}

void ringDemap(cf y, float noiseVar, float* llr) {
    const RingTable& t = ringTable();
    const float yr = y.real(), yi = y.imag(), inv = 1.f / std::max(noiseVar, 1e-9f);
    alignas(32) float d[64];
    for (int i = 0; i < 64; i++) d[i] = (yr - t.re[i]) * (yr - t.re[i]) + (yi - t.im[i]) * (yi - t.im[i]);
    // bit b of the label is the same for all that is left after folding the other bits away: halve the table bit by bit, most significant first
    for (int b = 0; b < 6; b++) {
        const int step = 32 >> b;
        float m[2] = {1e30f, 1e30f};
        for (int i = 0; i < 64; i += 2 * step)
            for (int k = 0; k < step; k++) { m[0] = std::min(m[0], d[i + k]); m[1] = std::min(m[1], d[i + step + k]); }
        llr[b] = std::clamp((m[1] - m[0]) * inv, -50.f, 50.f);
    }
}

cf ringNearest(cf y) {
    const RingTable& t = ringTable();
    const float a = std::fabs(y.real()), b = std::fabs(y.imag());   // every quadrant is the first one mirrored
    int best = 0;
    float least = 1e30f;
    for (int i = 0; i < 16; i++) {
        const float d = (a - t.qre[i]) * (a - t.qre[i]) + (b - t.qim[i]) * (b - t.qim[i]);
        if (d < least) { least = d; best = i; }
    }
    return cf(std::copysign(t.qre[best], y.real()), std::copysign(t.qim[best], y.imag()));
}

cf qamMap(const uint8_t* bits, int bitsPerCell, bool shaped) {
    const int m = bitsPerCell / 2;
    if (shaped && m == 3) {
        auto level = [](const uint8_t* b) { return shapedLevel(((int)axisLevel(b, 3) + 7) / 2); };
        return cf(level(bits), level(bits + 3));
    }
    const float nrm = qamNorm(m);
    return cf(axisLevel(bits, m) * nrm, axisLevel(bits + m, m) * nrm);
}

void qamDemap(cf y, float noiseVar, int bitsPerCell, float* llr, bool shaped) {
    const int m = bitsPerCell / 2, M = 1 << m;
    shaped = shaped && m == 3;
    const float nrm = qamNorm(m);
    const float nv = std::max(noiseVar, 1e-9f);
    if (m == 3) {   // 64 points: the eight distances at once, then the least of each half of the Gray code
        float lev[8];
        for (int i = 0; i < 8; i++) lev[i] = shaped ? shapedLevel(i) : (float)(2 * i - 7) * nrm;
        const auto lo = [](float a, float b) { return a < b ? a : b; };
        for (int axis = 0; axis < 2; axis++) {
            const float v = axis ? y.imag() : y.real();
            float d[8];
            for (int i = 0; i < 8; i++) d[i] = (v - lev[i]) * (v - lev[i]);
            const float p01 = lo(d[0], d[1]), p23 = lo(d[2], d[3]), p45 = lo(d[4], d[5]), p67 = lo(d[6], d[7]);   // labels 000 001 011 010 110 111 101 100
            llr[axis * 3] = std::clamp((lo(p45, p67) - lo(p01, p23)) / nv, -50.f, 50.f);
            llr[axis * 3 + 1] = std::clamp((lo(p23, p45) - lo(p01, p67)) / nv, -50.f, 50.f);
            llr[axis * 3 + 2] = std::clamp((lo(lo(d[1], d[2]), lo(d[5], d[6])) - lo(lo(d[0], d[3]), lo(d[4], d[7]))) / nv, -50.f, 50.f);
        }
        return;
    }
    for (int axis = 0; axis < 2; axis++) {
        const float v = axis ? y.imag() : y.real();
        float d0[3], d1[3];
        for (int b = 0; b < m; b++) d0[b] = d1[b] = 1e30f;
        for (int i = 0; i < M; i++) {
            const float lev = shaped ? shapedLevel(i) : (float)(2 * i - (M - 1)) * nrm;
            const float d = (v - lev) * (v - lev);
            const unsigned g = (unsigned)i ^ ((unsigned)i >> 1);
            for (int b = 0; b < m; b++) {
                if ((g >> (m - 1 - b)) & 1) d1[b] = std::min(d1[b], d);
                else d0[b] = std::min(d0[b], d);
            }
        }
        for (int b = 0; b < m; b++) llr[axis * m + b] = std::clamp((d1[b] - d0[b]) / nv, -50.f, 50.f);
    }
}

// ---- configuration and layout -----------------------------------------------------------------------------------------

OfdmConfig ofdmPreset(double bandwidthHz, int bitsPerCell, int nSymbols) {
    OfdmConfig c;
    c.fftSize = 512;
    c.cpLen = 96;
    const double df = c.fs / c.fftSize;
    c.numCarriers = (int)std::lround(bandwidthHz / df);
    c.centerHz = 300 + 0.5 * c.numCarriers * df;
    c.bitsPerCell = bitsPerCell;
    c.nSymbols = nSymbols;
    return c;
}

int coreSign(uint32_t coreSeed, int pair) { return hash32(coreSeed, (uint32_t)pair, 5u) & 1 ? -1 : 1; }

OfdmLayout::OfdmLayout(const OfdmConfig& c) : c_(c) {
    if (c_.bitsPerCell != 2 && c_.bitsPerCell != 4 && c_.bitsPerCell != 6) throw std::invalid_argument("bitsPerCell");
    if (c_.rings64 && (c_.bitsPerCell != 6 || c_.shaped64)) throw std::invalid_argument("rings");
    if (c_.pilotDy < 1 || c_.pilotDx % c_.pilotDy) throw std::invalid_argument("pilot grid");
    const double df = spacingHz();
    const int firstBin = (int)std::lround((c_.centerHz - 0.5 * c_.numCarriers * df) / df);
    if (firstBin < 1 || firstBin + c_.numCarriers >= c_.fftSize / 2) throw std::invalid_argument("band outside 0..fs/2");
    const int K = c_.numCarriers;
    if (c_.preambleWord >= 0 && (c_.preambleWord >= kCoreWords || c_.coreCarriers % kCoreWords != 1 || K < c_.coreCarriers || c_.stripes)) throw std::invalid_argument("preamble word");
    // Everything below depends on these fields only.
    using Key = std::tuple<double, int, int, double, int, int, int, int, int, int, int, uint32_t, int, int, uint32_t, bool>;
    const Key key(c_.fs, c_.fftSize, c_.numCarriers, c_.centerHz, c_.nSymbols, c_.pilotDx, c_.pilotDy, c_.contSpacing, c_.bitsPerCell, c_.robustCells, c_.robustBits,
                  c_.seed, c_.preambleWord, c_.coreCarriers, c_.coreSeed, c_.stripes);
    static std::mutex mu;
    static std::map<Key, std::shared_ptr<const Tables>> cache;
    {
        std::lock_guard<std::mutex> lk(mu);
        const auto it = cache.find(key);
        if (it != cache.end()) { t_ = it->second; return; }
    }
    const auto w = std::make_shared<Tables>();
    auto store = [&]() {
        std::lock_guard<std::mutex> lk(mu);
        if (cache.size() >= 64) cache.clear();   // holders keep theirs
        cache.emplace(key, w);
    };
    t_ = w;
    w->firstBin = firstBin;
    if (c_.preambleWord >= 0) {
        if (c_.preambleWord >= kCoreWords || c_.coreCarriers % kCoreWords != 1 || K < c_.coreCarriers || c_.stripes) throw std::invalid_argument("preamble word");
        w->core.assign((size_t)c_.coreCarriers, 1);
        for (int j = 0; j + 1 < c_.coreCarriers; j++)
            w->core[(size_t)j + 1] = (int8_t)(w->core[(size_t)j] * coreSign(c_.coreSeed, j) * (std::popcount((unsigned)(c_.preambleWord & (j % kCoreWords))) & 1 ? -1 : 1));
    }
    w->contMask.assign(K, 0);
    w->contMask[0] = w->contMask[K - 1] = 1;
    if (c_.contSpacing > 0)
        for (int k = 0; k < K; k += c_.contSpacing) w->contMask[k] = 1;
    w->dataCarriers.resize(c_.nSymbols);
    std::vector<std::vector<int>> perm(c_.nSymbols);
    size_t maxD = 0;
    for (int s = 0; s < c_.nSymbols; s++) {
        for (int k = 0; k < K; k++)
            if (!isPilot(s, k) && !isEmpty(k)) w->dataCarriers[s].push_back(k);
        const int D = (int)w->dataCarriers[s].size();
        maxD = std::max<size_t>(maxD, D);
        int a = (int)std::lround(D * 0.6180339887) + (s % 7);
        while (std::gcd(a, D) != 1) a++;
        perm[s].resize(D);
        for (int r = 0; r < D; r++) perm[s][r] = (int)(((long long)r * a) % D);
    }
    for (size_t r = 0; r < maxD; r++)   // time interleaver: round robin over symbols
        for (int s = 0; s < c_.nSymbols; s++)
            if (r < w->dataCarriers[s].size()) w->cells.push_back({(uint16_t)s, (uint16_t)w->dataCarriers[s][perm[s][r]]});
    if (c_.robustCells == 0) { store(); return; }
    if ((c_.robustBits != 2 && c_.robustBits != 4) || c_.robustBits > c_.bitsPerCell) throw std::invalid_argument("robust cells");
    // Every symbol gets its share n of the robust cells by its data carriers, spread evenly over them from a start that steps through T even phases: the
    // step of 20 phases gives the carriers nearly the same number too.
    std::vector<std::vector<uint8_t>> mask((size_t)c_.nSymbols, std::vector<uint8_t>((size_t)K, 0));
    const long long R = c_.robustCells, T = c_.nSymbols;
    const long long all = (long long)w->cells.size();
    long long count = 0, before = 0;
    for (int s = 0; s < c_.nSymbols; s++) {
        const long long D = (long long)w->dataCarriers[s].size(), n = (before + D) * R / all - before * R / all, phase = s * 20 % T * D / T;
        before += D;
        for (long long i = 0; i < D; i++) count += mask[s][(size_t)w->dataCarriers[s][(size_t)i]] = (i * n + phase) % D < n;
    }
    if (count != R) throw std::invalid_argument("robust cells");   // more than there are cells
    uint32_t at = 0;
    for (const Cell& cl : w->cells) {
        w->robust.push_back(mask[cl.sym][cl.car]);
        w->bit0.push_back(at);
        at += w->robust.back() ? c_.robustBits : c_.bitsPerCell;
    }
    store();
}

size_t OfdmLayout::countDataCells(const OfdmConfig& c) {
    if (c.bitsPerCell != 2 && c.bitsPerCell != 4 && c.bitsPerCell != 6) throw std::invalid_argument("bitsPerCell");
    if (c.pilotDy < 1 || c.pilotDx % c.pilotDy) throw std::invalid_argument("pilot grid");
    const double df = c.fs / c.fftSize;
    const int first = (int)std::lround((c.centerHz - 0.5 * c.numCarriers * df) / df);
    if (first < 1 || first + c.numCarriers >= c.fftSize / 2) throw std::invalid_argument("band outside 0..fs/2");
    const int K = c.numCarriers;
    const bool stripes = c.stripes && K >= 400;
    auto empty = [&](int k) { return stripes && ((k >= 24 && k < 48) || (k >= 64 && k < 74)); };
    auto cont = [&](int k) { return k == 0 || k == K - 1 || (c.contSpacing > 0 && k % c.contSpacing == 0); };
    if (K < 1) return 0;
    // the scattered pilots of symbol s depend on s % Dy only: count each of the Dy patterns once
    size_t total = 0;
    for (int r = 0; r < c.pilotDy && r < c.nSymbols; r++) {
        const int off = r * (c.pilotDx / c.pilotDy);
        size_t d = 0;
        for (int k = 0; k < K; k++)
            if (!empty(k) && !cont(k) && k % c.pilotDx != off) d++;
        const int syms = (c.nSymbols - 1 - r) / c.pilotDy + 1;
        total += d * (size_t)syms;
    }
    return total;
}

bool OfdmLayout::isPilot(int s, int k) const {
    if (isEmpty(k)) return false;
    if (t_->contMask[k]) return true;
    return k % c_.pilotDx == (s % c_.pilotDy) * (c_.pilotDx / c_.pilotDy);
}

cf OfdmLayout::pilotValue(int s, int k) const {
    const bool cont = t_->contMask[k];
    const uint32_t h = cont ? hash32(c_.seed ^ 1u, (uint32_t)k, 7u) : hash32(c_.seed, (uint32_t)s, (uint32_t)k);
    return cf((h & 1) ? -c_.pilotBoost : c_.pilotBoost, 0.f);
}

cf OfdmLayout::preambleValue(int k) const {
    if (isEmpty(k)) return cf(0.f, 0.f);
    if (!t_->core.empty() && k >= coreCarrier() && k < coreCarrier() + c_.coreCarriers) return cf(t_->core[(size_t)(k - coreCarrier())] * c_.preambleBoost, 0.f);
    return cf((hash32(c_.seed ^ 2u, (uint32_t)k, 3u) & 1) ? -c_.preambleBoost : c_.preambleBoost, 0.f);
}

// ---- modulator --------------------------------------------------------------------------------------------------------

float OfdmModulator::paprDb(const std::vector<float>& x) {
    double pk = 0, e = 0;
    for (float v : x) { pk = std::max(pk, (double)v * v); e += (double)v * v; }
    if (e <= 0) return 0;
    return (float)(10 * std::log10(pk / (e / x.size())));
}

namespace {
float taperGain(float x) { const float s = std::sin(0.5f * 3.14159265f * x); return s * s; }   // raised cosine, 0 .. 1
}  // namespace

std::vector<float> OfdmModulator::modulateFrame(const std::vector<uint8_t>& bitsIn, const std::function<float(int, int)>& gain) const {
    const OfdmConfig& c = L_.cfg();
    const int N = c.fftSize, K = c.numCarriers, P = L_.symbolLen();
    std::vector<uint8_t> bits = bitsIn;
    bits.resize(L_.bitsPerFrame(), 0);
    // carrier values per frame symbol
    std::vector<std::vector<cf>> X(c.nSymbols + 1, std::vector<cf>(K));
    for (int k = 0; k < K; k++) X[0][k] = L_.preambleValue(k);
    for (int s = 0; s < c.nSymbols; s++)
        for (int k = 0; k < K; k++)
            if (L_.isPilot(s, k)) X[s + 1][k] = L_.pilotValue(s, k);
    const auto& cells = L_.cells();
    for (size_t j = 0; j < cells.size(); j++) {
        const uint8_t* b = &bits[L_.cellBit0(j)];
        X[cells[j].sym + 1][cells[j].car] = c.rings64 && !L_.isRobust(j) ? ringMap(b) : qamMap(b, L_.cellBits(j), c.shaped64);
    }

    const float scale = c.outRms / std::sqrt(0.5f * (float)K);
    const int fb = L_.firstBin(), W = c.wolaLen;
    std::vector<float> out((size_t)(c.nSymbols + 1) * P);
    std::vector<float> carry((size_t)std::max(0, c.wolaHead));
    // spectra are kept in bit-reversed order: carrier k sits at index br[k]; inBand marks the indices of the band's used bins
    const std::vector<uint32_t>& rev = fftPlan((size_t)N).rev;
    std::vector<uint32_t> br((size_t)K);
    for (int k = 0; k < K; k++) br[(size_t)k] = rev[(size_t)(fb + k)];
    std::vector<uint8_t> inBand((size_t)N, 0);
    for (int k = 0; k < K; k++) if (!L_.isEmpty(k)) inBand[br[(size_t)k]] = 1;
    // outer constellation points (an axis value on the outermost level), for the extension
    const float amaxOf[2] = {outerLevel(c.bitsPerCell, c.shaped64) - 1e-4f, outerLevel(c.robustBits, false) - 1e-4f};   // normal and robust cells
    std::vector<std::vector<uint8_t>> outer;
    if (c.aceIterations > 0) {
        outer.assign(c.nSymbols + 1, std::vector<uint8_t>(K, 0));
        for (size_t j = 0; j < cells.size(); j++) {
            const auto& cl = cells[j];
            if (c.rings64 && !L_.isRobust(j)) {   // the outer ring, along its radius
                outer[cl.sym + 1][cl.car] = std::norm(X[cl.sym + 1][cl.car]) > kRingRadii[3] * kRingRadii[3] * 0.99f ? 4 : 0;
                continue;
            }
            const float amax = amaxOf[L_.isRobust(j)];
            outer[cl.sym + 1][cl.car] = (uint8_t)((std::fabs(X[cl.sym + 1][cl.car].real()) > amax ? 1 : 0) | (std::fabs(X[cl.sym + 1][cl.car].imag()) > amax ? 2 : 0));
        }
    }
    if (gain)
        for (int t = 0; t <= c.nSymbols; t++)
            for (int k = 0; k < K; k++) X[t][k] *= gain(t, k);
    double dataPow = 0;   // mean sum |X|^2 of a data symbol (the body's mean power times N)
    for (int t = 1; t <= c.nSymbols; t++) for (int k = 0; k < K; k++) dataPow += std::norm(X[t][k]);
    dataPow /= std::max(1, c.nSymbols);
    std::vector<cf> body, C, dx, d;
    auto shape = [&](int t) {   // symbol t with its peaks lowered, into body
        body.assign((size_t)N, cf(0, 0));
        for (int k = 0; k < K; k++) body[br[k]] = X[t][k];
        toTimeBr(body);   // z[n] = sum X_k exp(+j 2 pi bin n / N)
        if (c.aceIterations > 0 && t > 0) {
            // active constellation extension: the clipped-off part, projected on the allowed moves (outer points, outward), step chosen by the peak
            C.resize(N); dx.resize(N); d.resize(K);
            std::vector<cf> Xc(X[t]);
            const float A = (float)std::sqrt(dataPow) * std::pow(10.f, c.aceDb / 20.f), A2 = A * A;
            for (int it = 0; it < c.aceIterations; it++) {
                bool over = false;
                for (int n = 0; n < N; n++) {
                    const float q = std::norm(body[n]);
                    if (q > A2) { C[n] = body[n] * (A / std::sqrt(q) - 1.f); over = true; } else C[n] = cf(0, 0);
                }
                if (!over) break;   // every peak is under the target: nothing more to move
                toFreqBr(C);
                std::fill(dx.begin(), dx.end(), cf(0, 0));
                bool any = false;
                for (int k = 0; k < K; k++) {
                    d[k] = cf(0, 0);
                    if (!outer[t][k]) continue;
                    const cf v = C[br[k]] / (float)N, x0 = X[t][k];
                    if (outer[t][k] == 4) d[k] = x0 * (std::max(0.f, v.real() * x0.real() + v.imag() * x0.imag()) / std::norm(x0));
                    else d[k] = cf((outer[t][k] & 1) && v.real() * x0.real() > 0 ? v.real() : 0.f, (outer[t][k] & 2) && v.imag() * x0.imag() > 0 ? v.imag() : 0.f);
                    dx[br[k]] = d[k];
                    any = any || d[k] != cf(0, 0);
                }
                if (!any) break;    // no allowed move left: later passes would repeat this one
                toTimeBr(dx);
                float pk[4];
                const float mus[4] = {0.5f, 1.f, 2.f, 4.f};
                stepPeaks(body, dx, mus, pk);
                float best = 0, bestPk = 1e30f;
                for (int m = 0; m < 4; m++) if (pk[m] < bestPk) { bestPk = pk[m]; best = mus[m]; }
                // the new symbol is body + best dx, plus the transform of what the cap took back (usually nothing)
                for (int n = 0; n < N; n++) body[n] += best * dx[n];
                bool capped = false;
                std::fill(C.begin(), C.end(), cf(0, 0));
                for (int k = 0; k < K; k++) {
                    if (!outer[t][k]) continue;
                    const cf want = Xc[k] + best * d[k];
                    cf nx = want;
                    const cf x0 = X[t][k];
                    if (outer[t][k] == 4) {
                        if (std::norm(nx) > c.aceCap * c.aceCap * std::norm(x0)) nx = x0 * c.aceCap;
                    } else {
                    if (std::fabs(nx.real()) > c.aceCap * std::fabs(x0.real())) nx.real(std::copysign(c.aceCap * std::fabs(x0.real()), x0.real()));
                    if (std::fabs(nx.imag()) > c.aceCap * std::fabs(x0.imag())) nx.imag(std::copysign(c.aceCap * std::fabs(x0.imag()), x0.imag()));
                    }
                    Xc[k] = nx;
                    if (nx != want) { C[br[k]] = nx - want; capped = true; }
                }
                if (capped) {
                    toTimeBr(C);
                    for (int n = 0; n < N; n++) body[n] += C[n];
                }
            }
        }
        if (c.clipRatioDb > 0) {
            for (int it = 0; it < c.clipIterations; it++) {
                double e = 0;
                for (const cf& v : body) e += std::norm(v);
                // the boosted preamble is clipped harder, so its peaks stay near those of the data
                const float ratioDb = t == 0 && c.preambleBoost > 1.f ? c.clipRatioDb - 2.f : c.clipRatioDb;
                const float amp = t == 0 && c.preambleAbsClip ? (float)std::sqrt(dataPow) * std::pow(10.f, c.clipRatioDb / 20.f)
                                                              : (float)std::sqrt(e / N) * std::pow(10.f, ratioDb / 20.f);
                const float amp2 = amp * amp;
                bool clipped = false;
                for (cf& v : body) {
                    const float q = std::norm(v);
                    if (q > amp2) { v *= amp / std::sqrt(q); clipped = true; }
                }
                if (!clipped) break;   // nothing over the level: the in-band filter would give the same symbol back
                toFreqBr(body);
                const float invN = 1.f / (float)N;
                for (int b = 0; b < N; b++) body[b] = inBand[b] ? body[b] * invN : cf(0, 0);
                toTimeBr(body);
            }
        }
    };
    for (int t = 0; t <= c.nSymbols; t++) {
        shape(t);
        float* o = &out[(size_t)t * P];
        for (int i = 0; i < c.cpLen; i++) o[i] = body[N - c.cpLen + i].real() * scale;
        for (int i = 0; i < N; i++) o[c.cpLen + i] = body[i].real() * scale;
        if (W > 0) {
            // cross-fade over [-W, Wh) around each data symbol's start: the symbol's prefix extended back by W samples fades in on top of the
            // previous symbol, whose fade out continues cyclically (carry) over the first Wh samples of this one
            const int Wh = c.wolaHead, Wx = W + Wh;
            if (t == 0) for (int i = 0; i < c.taperHead; i++) o[i] *= taperGain((i + 0.5f) / (float)c.taperHead);
            else
                for (int i = 0; i < Wx; i++) {
                    const int j = i - W;
                    const float g = taperGain((i + 0.5f) / (float)Wx);
                    if (j < 0) o[j] += body[N - c.cpLen + j].real() * scale * g;
                    else o[j] = o[j] * g + carry[j];
                }
            if (t < c.nSymbols) {
                for (int i = 0; i < Wx; i++) {
                    const int j = P - W + i;
                    const float g = taperGain((Wx - i - 0.5f) / (float)Wx);
                    if (j < P) o[j] *= g; else carry[j - P] = body[j - P].real() * scale * g;   // sample P + m of this symbol is body[m]
                }
            } else {   // the frame's last symbol fades out inside its own tail
                for (int i = 0; i < W; i++) o[P - 1 - i] *= taperGain((i + 0.5f) / (float)W);
            }
        } else {
            for (int i = 0; i < c.taperHead; i++) o[i] *= taperGain((i + 0.5f) / (float)c.taperHead);
            for (int i = 0; i < c.taperTail; i++) o[P - 1 - i] *= taperGain((i + 0.5f) / (float)c.taperTail);
        }
    }
    return out;
}

// ---- receiver ---------------------------------------------------------------------------------------------------------

// Measurement switches (tests compare the receiver with and without a step); read once.
static bool rxDebugOff(const char* name) {
    static const bool noBlank = std::getenv("KAALM_RX_NOBLANK") != nullptr, noCpe = std::getenv("KAALM_RX_NOCPE") != nullptr,
                      noBurst = std::getenv("KAALM_RX_NOBURST") != nullptr;
    const std::string n(name);
    return n == "KAALM_RX_NOBLANK" ? noBlank : n == "KAALM_RX_NOCPE" ? noCpe : noBurst;
}

std::vector<cf> OfdmReceiver::symbolBins(const std::vector<cf>& z, int symStart, double cfoHz) const {
    return symbolBins(z, symStart, cfoHz + L_.cfg().rxShiftBins * L_.spacingHz(), L_.firstBin(), L_.cfg().numCarriers);
}

std::vector<cf> OfdmReceiver::symbolBins(const std::vector<cf>& z, int symStart, double cfoHz, int first, int count) const {
    const OfdmConfig& c = L_.cfg();
    const int N = c.fftSize;
    const int w0 = symStart + c.cpLen / 4;   // FFT window: inside the cyclic prefix, a quarter in (the middle position cost AWGN base-layer margin at 14 dB)
    std::vector<cf> a(N, cf(0, 0));
    const double dphi = -2 * kPi * cfoHz / c.fs;
    {   // rotate by exp(j dphi idx) with a phasor recurrence (a sin and cos per sample cost more than the FFT)
        const std::complex<double> step = std::polar(1.0, dphi);
        std::complex<double> ph = std::polar(1.0, dphi * (double)w0);
        for (int i = 0; i < N; i++) {
            const size_t idx = (size_t)(w0 + i);
            if (idx >= z.size()) break;
            a[i] = z[idx] * cf((float)ph.real(), (float)ph.imag());
            ph *= step;
            if ((i & 255) == 255) ph /= std::abs(ph);
        }
    }
    // Impulse noise (static crashes, switching spikes): a burst far above the symbol's own level is set to zero before the FFT. OFDM itself
    // stays under about 12 dB above its mean power; the threshold is 15 dB above the median based mean, so a clean symbol is never touched,
    // and a constant interferer raises the median with it.
    if (!rxDebugOff("KAALM_RX_NOBLANK")) {
        std::vector<float> p2(N);
        for (int i = 0; i < N; i++) p2[i] = std::norm(a[i]);
        const auto limit = [](float median) { return 31.6f * median / 0.693f; };
        float top = 0;
        for (int i = 0; i < N; i++) top = std::max(top, p2[i]);
        int over = 0;
        for (int i = 0; i < N; i++) over += limit(p2[i]) >= top;
        // When at least half of the samples put the strongest one under their limit, the median does too: no burst, and no need to look for the median.
        float thr = 0;
        if (over < N - N / 2) {
            std::vector<float> m(p2);
            std::nth_element(m.begin(), m.begin() + N / 2, m.end());
            thr = limit(m[N / 2]);
        }
        if (thr > 0)
            for (int i = 0; i < N; i++)
                if (p2[i] > thr) for (int j = std::max(0, i - 4); j <= std::min(N - 1, i + 4); j++) a[j] = cf(0, 0);
    }
    fft(a, false);
    std::vector<cf> y((size_t)count);
    const float s = 1.f / (float)N;
    for (int i = 0; i < count; i++) y[(size_t)i] = a[(size_t)(((first + i) % N + N) % N)] * s;
    return y;
}

namespace {
// The signs of the products of a preamble's neighbouring carriers.
std::vector<float> pairSigns(const OfdmLayout& L) {
    const int K = L.cfg().numCarriers;
    std::vector<float> sg((size_t)K), ws((size_t)std::max(0, K - 1));
    for (int k = 0; k < K; k++) { const float v = L.preambleValue(k).real(); sg[(size_t)k] = v > 0 ? 1.f : v < 0 ? -1.f : 0.f; }
    for (int k = 0; k + 1 < K; k++) ws[(size_t)k] = sg[(size_t)k] * sg[(size_t)k + 1];
    return ws;
}

// out[i] = sum of ws[k] p[i + k] over k = 0, step, 2 step ... below count. Sixteen places at a time with their sums in registers; every sum adds in the order of k.
template <class T>
void slidingSums(const T* p, const float* ws, int count, int step, int n, T* out) {
    typedef T V __attribute__((vector_size(16)));
    constexpr int L = (int)(16 / sizeof(T)), R = 8;
    int i = 0;
    for (; i + R * L <= n; i += R * L) {
        V s[R] = {};
        for (int k = 0; k < count; k += step) {
            const T w = (T)ws[k];
            V x[R];
            std::memcpy(x, p + i + k, sizeof x);
            for (int r = 0; r < R; r++) s[r] += w * x[r];
        }
        std::memcpy(out + i, s, sizeof s);
    }
    for (; i < n; i++) {
        T s = 0;
        for (int k = 0; k < count; k += step) s += (T)ws[k] * p[i + k];
        out[i] = s;
    }
}

// How well the pairs [from, to) match at one place. Y[0] is carrier 0.
struct PairMatch {
    std::complex<double> acc = 0;
    double mag = 1e-20, sq = 1e-30;
    PairMatch(const std::vector<cf>& Y, const std::vector<float>& ws, int from, int to) {
        for (int k = from; k < to; k++) {
            const std::complex<double> u = std::complex<double>(Y[(size_t)k]) * std::conj(std::complex<double>(Y[(size_t)k + 1]));
            acc += (double)ws[(size_t)k] * u;
            mag += std::abs(u);
            sq += std::norm(u);
        }
    }
    void add(const PairMatch& o) { acc += o.acc; mag += o.mag; sq += o.sq; }
    double rank() const { return std::abs(acc) / std::sqrt(sq); }
};

// The other signals of a search are looked for in groups, each with one correlation over the carriers its members have in common: a shared core with its
// 16 words, or one seed at several widths (their preambles begin with the same signs: the narrowest is searched, the wider ones are checked at the place found).
struct SeedGroup {
    bool core = false;
    bool unknownOnly = false;      // a core too short to find a signal by: its members have groups of their own, this one is for the words none of them has
    std::vector<size_t> members;   // indices into the others, widest first
    std::vector<float> ws;
    int lo = 0, hi = 0;            // places (FFT bin of the first searched carrier) to try, both included
    struct { double rank = -1, metric = -1, frac = 0; long start = 0; int place = 0, word = -1; } best;
};
int rxPlace(const OfdmLayout& L) { return L.firstBin() + L.cfg().rxShiftBins; }   // the bin carrier 0 arrives in when there is no offset
constexpr double kCheckRank = 3.5;   // a fainter best match is chance (a real one in use is above 4.5): not worth the check
constexpr int kMinOuter = 64;        // pairs outside the core from which they are checked by themselves
constexpr int kMinCorePairs = 64;    // a shorter core matches too faintly in noise: those signals are searched over all their carriers, each by itself
constexpr double kOuterRank = 4;     // the carriers a wider signal has beyond the narrower one match by themselves: chance gives about 1 at the one place tried
constexpr double kOuterPart = 0.5;   // ... or half of what a clean signal gives there, when that is less (fewer than 64 such carriers)
}  // namespace

OfdmAcq OfdmReceiver::acquire(const std::vector<cf>& z, bool otherTiming) const { return search(z, otherTiming, {}).acq[0]; }

OfdmSearch OfdmReceiver::search(const std::vector<cf>& z, bool otherTiming, const std::vector<const OfdmReceiver*>& others) const {
    const OfdmConfig& c = L_.cfg();
    const int N = c.fftSize, cp = c.cpLen, P = L_.symbolLen(), K = c.numCarriers;
    OfdmSearch res;
    res.acq.resize(1 + others.size());
    const long n = (long)z.size();
    const long lastD = n - N - cp - 1;   // last usable CP start for the correlation
    if (lastD < 2L * P) return res;
    // sliding cyclic-prefix correlation
    std::vector<std::complex<double>> pc(n - N + 1);
    std::vector<double> pe(n - N + 1);
    pc[0] = 0; pe[0] = 0;
    for (long i = 0; i < n - N; i++) {
        pc[i + 1] = pc[i] + std::complex<double>(z[i]) * std::conj(std::complex<double>(z[i + N]));
        pe[i + 1] = pe[i] + 0.5 * (std::norm(z[i]) + std::norm(z[i + N]));
    }
    const long M0 = (lastD + 1) / P;
    std::vector<std::complex<double>> S(P, 0);
    std::vector<double> E(P, 0);
    for (long m = 0; m < M0; m++) {   // symbol by symbol: straight through the samples
        const std::complex<double>* c0 = pc.data() + m * P;
        const double* e0 = pe.data() + m * P;
        for (int phi = 0; phi < P; phi++) S[phi] += c0[phi + cp] - c0[phi];
        for (int phi = 0; phi < P; phi++) E[phi] += e0[phi + cp] - e0[phi];
    }
    int best = 0;
    double bm = -1;
    for (int phi = 0; phi < P; phi++) {
        const double mt = std::abs(S[phi]) / (E[phi] + 1e-20);
        if (mt > bm) { bm = mt; best = phi; }
    }
    // A second KAAL signal right beside ours (inside the channel filter's offset allowance) has the same symbol length and its own timing. When it is the
    // stronger one the highest peak is its timing, where our preamble is never found. The caller asks for the second peak (away from the first by more than a prefix) when
    // its searches keep failing; never at once, because with one signal the second peak is nothing and the preamble test, tolerant of timing, still fires there.
    int second = -1;
    {
        // it must stand out of the correlation's own floor (the median over all timings), however far under the first peak it is
        std::vector<double> all((size_t)P);
        for (int phi = 0; phi < P; phi++) all[(size_t)phi] = std::abs(S[phi]) / (E[phi] + 1e-20);
        std::nth_element(all.begin(), all.begin() + P / 2, all.end());
        double sm = 3.0 * all[(size_t)(P / 2)];
        for (int phi = 0; phi < P; phi++) {
            const int dist = std::min((phi - best + P) % P, (best - phi + P) % P);
            if (dist <= cp) continue;
            const double mt = std::abs(S[phi]) / (E[phi] + 1e-20);
            if (mt > sm) { sm = mt; second = phi; }
        }
    }

    // frame start (which symbol slot is the preamble) and integer offset from the preamble
    const int Smax = (int)std::ceil(c.maxCfoHz / L_.spacingHz());
    struct { double metric = -1, rank = -1, cfo = 0; long start = 0; } b;
    // The integer carrier offset: the known preamble is compared with the bins shifted by sh, over ALL K carriers (the margin of the bins
    // reaches past the band on both sides). A narrow band (a few dozen carriers) then still finds an offset of several kHz; with only the
    // band's own bins the overlap shrank with the shift and a 1 kHz band could not be found 1.2 kHz off.
    // The preamble is real +-1, so acc(sh) = sum_k s_k s_{k+1} u(k + sh) with u(m) = Y(m) conj(Y(m+1)) is a signed sum of the adjacent bin products, and
    // nrm(sh) = sum_k |Y(k+sh)| |Y(k+1+sh)| a window sum of the same products' magnitudes (prefix sums). The signs come from one table, not a hash per pair.
    const std::vector<float> ws = pairSigns(L_);
    std::vector<SeedGroup> groups;
    std::vector<size_t> order(others.size());
    for (size_t i = 0; i < order.size(); i++) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](size_t x, size_t y) { return others[x]->L_.cfg().numCarriers > others[y]->L_.cfg().numCarriers; });
    for (size_t i : order) {
        const OfdmLayout& L = others[i]->L_;
        const bool word = L.cfg().preambleWord >= 0, core = word && L.cfg().coreCarriers - 1 >= kMinCorePairs;
        if (word && !core) {
            auto h = std::find_if(groups.begin(), groups.end(), [](const SeedGroup& x) { return x.unknownOnly; });
            const int at = rxPlace(L) + L.coreCarrier();
            if (h == groups.end()) {
                groups.emplace_back();
                h = groups.end() - 1;
                h->core = h->unknownOnly = true;
                h->lo = at - Smax;
                h->hi = at + Smax;
                for (int j = 0; j + 1 < L.cfg().coreCarriers; j++) h->ws.push_back((float)coreSign(L.cfg().coreSeed, j));
            }
            h->members.push_back(i);
            h->lo = std::min(h->lo, at - Smax);
            h->hi = std::max(h->hi, at + Smax);
        }
        SeedGroup* g = nullptr;
        for (SeedGroup& h : groups) if (!h.unknownOnly && h.core == core && (core || others[h.members[0]]->L_.cfg().seed == L.cfg().seed)) g = &h;
        const int place = rxPlace(L) + (core ? L.coreCarrier() : 0);
        if (!g) { groups.emplace_back(); g = &groups.back(); g->core = core; g->lo = place - Smax; g->hi = place + Smax; }
        g->members.push_back(i);
        g->lo = std::min(g->lo, place - Smax);
        g->hi = std::max(g->hi, place + Smax);
        if (!core) g->ws = pairSigns(L);
        else if (g->ws.empty()) for (int j = 0; j + 1 < L.cfg().coreCarriers; j++) g->ws.push_back((float)coreSign(L.cfg().coreSeed, j));
    }
    const int nsh = 2 * Smax + 1, pairs = (int)ws.size();
    int lowBin = rxPlace(L_) - Smax, endBin = rxPlace(L_) + Smax + K;
    for (const SeedGroup& g : groups) { lowBin = std::min(lowBin, g.lo); endBin = std::max(endBin, g.hi + (int)g.ws.size() + 1); }
    const int nb = endBin - lowBin, at = rxPlace(L_) - Smax - lowBin;
    std::vector<double> ur((size_t)nb), ui((size_t)nb), pa((size_t)nb + 1), pq((size_t)nb + 1), ar((size_t)nsh), ai((size_t)nsh);
    std::vector<float> fr, fi, gr, gi, iq, top;   // the groups' correlations: single precision is far finer than the noise
    if (!groups.empty()) { fr.resize((size_t)nb); fi.resize((size_t)nb); }
    // A second peak this near the first in height is a signal of its own (one signal's correlation away from its peak stays under a twentieth of it): it is
    // tried as well, and the better preamble match wins. A fainter one only on the caller's word.
    const bool secondClear = second >= 0 && std::abs(S[second]) / (E[second] + 1e-20) >= 0.12 * bm;
    for (int cand = 0; cand < 2; cand++) {
    const int phase = (cand == 0) != (otherTiming && second >= 0) ? best : second;
    if (cand && (otherTiming || !secondClear)) break;   // both tried: the better preamble match of the two wins
    const double fFrac = -std::arg(S[phase]) * c.fs / (2 * kPi * N);
    // The overlapped symbol joins pull the correlation peak a little early. When the signal begins with the first sample (a recording), the preamble
    // is then found just before it (j = -1), as long as the FFT window, cpLen / 4 further on, is inside the samples.
    for (int j = -1; j <= c.nSymbols; j++) {
        const long d = phase + (long)j * P;
        if (d < -(long)(cp / 4)) continue;
        if (d + P > n) break;   // the preamble symbol must be there; the frame after it may still be arriving
        const std::vector<cf> Y = symbolBins(z, (int)d, fFrac, lowBin, nb);
        std::vector<double> mag((size_t)nb);
        for (int m = 0; m < nb; m++) {   // the length: in double precision the squares are exact, and no call for each is needed
            const double re = Y[(size_t)m].real(), im = Y[(size_t)m].imag();
            mag[(size_t)m] = (float)std::sqrt(re * re + im * im);
        }
        pa[0] = 0;
        pq[0] = 0;
        for (int m = 0; m + 1 < nb; m++) {
            const std::complex<double> u = std::complex<double>(Y[(size_t)m]) * std::conj(std::complex<double>(Y[(size_t)m + 1]));
            ur[(size_t)m] = u.real(); ui[(size_t)m] = u.imag();
            pa[(size_t)m + 1] = pa[(size_t)m] + mag[(size_t)m] * mag[(size_t)m + 1];
            pq[(size_t)m + 1] = pq[(size_t)m] + std::norm(u);
        }
        double nrmMax = 0;
        for (int i = 0; i < nsh; i++) nrmMax = std::max(nrmMax, pa[(size_t)(i + at + pairs)] - pa[(size_t)(i + at)]);
        slidingSums(ur.data() + at, ws.data(), pairs, 1, nsh, ar.data());
        slidingSums(ui.data() + at, ws.data(), pairs, 1, nsh, ai.data());
        for (int sh = -Smax; sh <= Smax; sh++) {
            const int i = sh + Smax;
            const double nrm = (pa[(size_t)(i + at + pairs)] - pa[(size_t)(i + at)]) + 1e-20;
            // The rank below ignores level, so the faint spill beside a narrow band can out-rank the preamble itself: a shift must hold signal.
            if (nrm < 0.1 * nrmMax) continue;
            const double acc = std::hypot(ar[(size_t)i], ai[(size_t)i]);
            const double mt = acc / nrm;
            // The metric alone is 1 for a shift whose window holds a single strong pair (the edge of the band: one product has nothing to disagree with), which a wide
            // search range reaches for a narrow band. The rank is the coherent sum in units of what random signs would give, acc / sqrt(sum |u|^2): about sqrt(K - 1) times the
            // metric for the true shift, about 1 for an edge overlap or noise.
            const double rk = acc / std::sqrt((pq[(size_t)(i + at + pairs)] - pq[(size_t)(i + at)]) + 1e-30);
            if (rk > b.rank) { b.rank = rk; b.metric = mt; b.start = d; b.cfo = fFrac + sh * L_.spacingHz(); }
        }
        if (groups.empty()) continue;
        for (int m = 0; m < nb; m++) { fr[(size_t)m] = (float)ur[(size_t)m]; fi[(size_t)m] = (float)ui[(size_t)m]; }
        for (SeedGroup& g : groups) {
            const int np = (int)g.ws.size(), ns = g.hi - g.lo + 1, g0 = g.lo - lowBin, rows = g.core ? kCoreWords : 1;
            gr.resize((size_t)(ns * rows));
            gi.resize((size_t)(ns * rows));
            for (int r = 0; r < rows; r++) {
                slidingSums(fr.data() + g0 + r, g.ws.data() + r, np - r, rows, ns, gr.data() + r * ns);
                slidingSums(fi.data() + g0 + r, g.ws.data() + r, np - r, rows, ns, gi.data() + r * ns);
            }
            for (int h = 1; h < rows; h *= 2)   // the Walsh transform of the partial sums: row w becomes the sum for word w
                for (int r = 0; r < rows; r++) {
                    if (r & h) continue;
                    for (std::vector<float>* v : {&gr, &gi}) {
                        float* x = v->data() + r * ns;
                        float* y = v->data() + (r + h) * ns;
                        for (int i = 0; i < ns; i++) { const float p = x[i], q = y[i]; x[i] = p + q; y[i] = p - q; }
                    }
                }
            double gMax = 0;
            for (int i = 0; i < ns; i++) gMax = std::max(gMax, pa[(size_t)(i + g0 + np)] - pa[(size_t)(i + g0)]);
            iq.resize((size_t)ns);
            top.resize((size_t)ns);
            for (int i = 0; i < ns; i++) {
                const double nrm = pa[(size_t)(i + g0 + np)] - pa[(size_t)(i + g0)];
                iq[(size_t)i] = nrm < 0.1 * gMax ? 0.f : (float)(1.0 / ((pq[(size_t)(i + g0 + np)] - pq[(size_t)(i + g0)]) + 1e-30));
            }
            for (int r = 0; r < rows; r++) {
                int from = 0, to = ns;   // a known word only within the offset range of its own place, a word of no signal known here anywhere
                if (g.core)
                    for (size_t i : g.members) {
                        const OfdmLayout& L = others[i]->L_;
                        if (L.cfg().preambleWord != r) continue;
                        if (g.unknownOnly) { to = 0; break; }
                        from = rxPlace(L) + L.coreCarrier() - Smax - g.lo;
                        to = from + nsh;
                    }
                const float* xr = gr.data() + r * ns;
                const float* xi = gi.data() + r * ns;
                for (int i = from; i < to; i++) top[(size_t)i] = (xr[i] * xr[i] + xi[i] * xi[i]) * iq[(size_t)i];
                for (int i = from; i < to; i++) {
                    if (top[(size_t)i] <= g.best.rank * std::abs(g.best.rank)) continue;
                    g.best.rank = std::sqrt((double)top[(size_t)i]);
                    g.best.metric = std::hypot(xr[i], xi[i]) / (pa[(size_t)(i + g0 + np)] - pa[(size_t)(i + g0)] + 1e-20);
                    g.best.frac = fFrac;
                    g.best.start = d;
                    g.best.place = g.lo + i;
                    g.best.word = g.core ? r : -1;
                }
            }
        }
    }
    }
    auto put = [](OfdmAcq& a, double metric, double rank, long start, double cfo) {
        a.metric = (float)metric;
        a.rank = (float)rank;
        a.found = metric > 0.3;
        a.frameStart = (int)std::max(0L, start);
        a.cfoHz = cfo;
    };
    put(res.acq[0], b.metric, b.rank, b.start, b.cfo);
    // Which member of a group it is. The place found must be in its own offset range, and all of its carriers must match there.
    for (const SeedGroup& g : groups) {
        const auto& f = g.best;
        if (!g.core && g.members.size() == 1) {
            put(res.acq[1 + g.members[0]], f.metric, f.rank, f.start, f.frac + (f.place - rxPlace(others[g.members[0]]->L_)) * L_.spacingHz());
            continue;
        }
        if (f.rank < kCheckRank) continue;
        bool known = false;
        for (size_t i : g.members) {
            const OfdmLayout& L = others[i]->L_;
            if (g.core && L.cfg().preambleWord != f.word) continue;
            known = true;
            const int Km = L.cfg().numCarriers, first = f.place - (g.core ? L.coreCarrier() : 0), np = (int)g.ws.size();
            if (std::abs(first - rxPlace(L)) > Smax) continue;
            const std::vector<float> w = pairSigns(L);
            const std::vector<cf> Y = symbolBins(z, (int)f.start, f.frac, first, Km);
            if (!g.core && Km - 1 > np) {
                const PairMatch outer(Y, w, np, Km - 1);
                if (outer.rank() < std::min(kOuterRank, kOuterPart * std::sqrt((double)(Km - 1 - np)))) continue;   // the narrower signal
            }
            if (g.core && Km - 1 - np >= kMinOuter) {
                const int c0 = L.coreCarrier();
                PairMatch outer(Y, w, 0, c0);
                outer.add(PairMatch(Y, w, c0 + np, Km - 1));
                if (outer.rank() < kOuterRank) {   // a known word in another signal than the one known here. With nothing sent out there it is a filter that cuts the band.
                    const PairMatch core(Y, w, c0, c0 + np);
                    if (outer.mag / (Km - 1 - np) > 0.25 * core.mag / np) known = false;
                    continue;
                }
            }
            const PairMatch all(Y, w, 0, Km - 1);
            put(res.acq[1 + i], std::abs(all.acc) / all.mag, all.rank(), f.start, f.frac + (first - rxPlace(L)) * L_.spacingHz());
            break;
        }
        if (g.core && !known) { put(res.unknown, f.metric, f.rank, f.start, f.frac); res.unknownWord = f.word; }
    }
    return res;
}

// The interpolated estimate carries the noise of the two or four reference tones it was drawn between. A channel that changes slowly
// over time and frequency allows averaging the estimate over a wider area, which removes most of that noise (about 1 dB of sensitivity in
// plain noise); a fading channel does not. Each superframe tries a few area sizes and keeps the one whose equalised data cells land
// closest to constellation points (the data cells took no part in making the estimate, so this is a fair test).
void OfdmReceiver::smoothEstimate(const std::vector<std::vector<cf>>& Y, std::vector<std::vector<cf>>& H, const std::vector<uint8_t>& hot,
                                  double theta, double omega, double rho) const {
    const OfdmConfig& c = L_.cfg();
    const int K = c.numCarriers, T = c.nSymbols;
    const double kc = 0.5 * (K - 1);
    const auto& cells = L_.cells();
    if (cells.empty() || T < 2 || K < 8) return;
    const NearestPoint nearest(L_);
    auto score = [&](const std::vector<std::vector<cf>>& h) {
        double e = 0;
        for (size_t j = 0; j < cells.size(); j++) {
            const int t = cells[j].sym + 1, k = cells[j].car;
            if (hot[k]) continue;
            const cf hh = h[t][k];
            if (std::norm(hh) < 1e-20f) { e += std::norm(Y[t][k]); continue; }
            const cf x = Y[t][k] / hh;
            e += std::norm(Y[t][k] - hh * nearest(j, x));
        }
        return e;
    };
    // the estimate without the timing slope and the per symbol rotation: smooth where the channel is
    std::vector<std::vector<cf>> rot(T + 1, std::vector<cf>(K)), G(T + 1, std::vector<cf>(K));
    for (int t = 1; t <= T; t++)
        for (int k = 0; k < K; k++) {
            const double a = theta * k + (omega + rho * (k - kc)) * t;
            rot[t][k] = cf((float)std::cos(a), (float)std::sin(a));
            G[t][k] = H[t][k] * std::conj(rot[t][k]);
        }
    static const int kTry[][2] = {{1, 2}, {2, 6}, {4, 16}, {8, 40}};   // half sizes in symbols and carriers
    double best = score(H);
    std::vector<std::vector<cf>> A(T + 1, std::vector<cf>(K)), B(T + 1, std::vector<cf>(K)), cand(T + 1, std::vector<cf>(K));
    for (const auto& w : kTry) {
        const int th = std::min(w[0], T - 1), fh = std::min(w[1], K - 1);
        for (int t = 1; t <= T; t++)   // along the carriers
            for (int k = 0; k < K; k++) {
                cf acc(0, 0);
                float ws = 0;
                for (int kk = std::max(0, k - fh); kk <= std::min(K - 1, k + fh); kk++) {
                    if (hot[kk] || L_.isEmpty(kk)) continue;
                    const float g = (float)(fh + 1 - std::abs(kk - k));
                    acc += G[t][kk] * g;
                    ws += g;
                }
                A[t][k] = ws > 0 ? acc / ws : G[t][k];
            }
        for (int t = 1; t <= T; t++)   // along the symbols
            for (int k = 0; k < K; k++) {
                cf acc(0, 0);
                float ws = 0;
                for (int tt = std::max(1, t - th); tt <= std::min(T, t + th); tt++) {
                    const float g = (float)(th + 1 - std::abs(tt - t));
                    acc += A[tt][k] * g;
                    ws += g;
                }
                B[t][k] = acc / ws;
            }
        for (int t = 1; t <= T; t++)
            for (int k = 0; k < K; k++) cand[t][k] = B[t][k] * rot[t][k];
        const double e = score(cand);
        if (e >= best) break;   // wider areas only get worse once the channel moves inside them
        best = e;
        H.swap(cand);
    }
}

namespace {
// cos and sin of first, first + step, first + 2 step ..: one multiplication each (the error stays under 1e-12 over a symbol's carriers)
class Turning {
public:
    Turning(double first, double step) : at_(std::polar(1.0, first)), by_(std::polar(1.0, step)) {}
    cf operator()() {
        const cf v((float)at_.real(), (float)at_.imag());
        at_ = {at_.real() * by_.real() - at_.imag() * by_.imag(), at_.real() * by_.imag() + at_.imag() * by_.real()};
        return v;
    }
private:
    std::complex<double> at_, by_;
};
// the sum of h[i] * conj(h[i - m]), eight at a time
cf lagProduct(const float* re, const float* im, int n, int m) {
    float r[8] = {}, q[8] = {};
    const float *a = re + m, *b = im + m;
    const int len = n - m;
    int i = 0;
    for (; i + 8 <= len; i += 8)
        for (int k = 0; k < 8; k++) { r[k] += a[i + k] * re[i + k] + b[i + k] * im[i + k]; q[k] += b[i + k] * re[i + k] - a[i + k] * im[i + k]; }
    for (; i < len; i++) { r[0] += a[i] * re[i] + b[i] * im[i]; q[0] += b[i] * re[i] - a[i] * im[i]; }
    for (int k = 1; k < 8; k++) { r[0] += r[k]; q[0] += q[k]; }
    return cf(r[0], q[0]);
}
}  // namespace

constexpr double kFastRate = 0.012;   // turns per symbol: above it the cells help to follow the channel (demod)
constexpr int kFastRounds = 3;
constexpr double kMostFreedom = 0.6;  // values of the channel per reference tone: the fastest fading that can be read stays under 0.4, another signal gives 0.8 to 1.2
constexpr int kPhaseRounds = 4;      // of taking out the common angle of every symbol
constexpr double kClearSnr = 4;       // and the SNR they need to be of use
constexpr double kClear = 15;         // a cell this far above the noise is taken as its nearest point

OfdmFrame OfdmReceiver::demodulateFrame(const std::vector<cf>& z, int start, double cfoHz) const { return demod(z, start, cfoHz, nullptr); }
OfdmFrame OfdmReceiver::demodulateFrameAided(const std::vector<cf>& z, int start, double cfoHz, const OfdmAid& aid) const { return demod(z, start, cfoHz, &aid); }

OfdmFrame OfdmReceiver::demod(const std::vector<cf>& z, int start, double cfoHz, const OfdmAid* aid) const {
    const OfdmConfig& c = L_.cfg();
    const int K = c.numCarriers, T = c.nSymbols, P = L_.symbolLen();
    OfdmFrame fr;
    const double cfoIn = cfoHz;   // what the caller asked for: the report below includes the first pass's correction
    double resid = 0;
    std::vector<std::vector<cf>> Y;
    std::vector<std::vector<cf>> Hk;   // time interpolated estimate per symbol at knot carriers (valid where known)
    std::vector<std::vector<uint8_t>> known;
    double sigma2 = 1e-6;
    double theta = 0, omega = 0, rho = 0;
    const double kc = 0.5 * (K - 1);
    std::vector<uint8_t> hot(K, 0);   // carriers with far more power than those around them: something else is transmitting there
    // Oscillator phase noise turns every carrier of a symbol by the same random angle. The estimate is smoothed over several symbols and its
    // phase model only follows a steady drift, so the wander also spoils the model and the noise measure. Each symbol's common angle is
    // measured after a first estimate (pilots, and data cells decision directed), taken out of the symbol, and the estimate made again.
    std::vector<cf> cpe(T + 1, cf(1, 0));
    std::vector<std::vector<cf>> H;
    const auto& cells = L_.cells();
    const NearestPoint nearest(L_);
    ChannelFit fit;
    bool fitted = false, foreign = false;
    double fitSnr = 0;
    std::vector<std::vector<ChannelKnot>> flat;   // the reference tones without the common phase drift and slope
    for (int round = 0; round < kPhaseRounds; round++) {
    for (int pass = 0; pass < 2; pass++) {
        Y.assign(T + 1, {});
        for (int t = 0; t <= T; t++) {
            Y[t] = symbolBins(z, start + t * P, cfoHz);
            if (cpe[t] != cf(1, 0)) for (cf& v : Y[t]) v *= cpe[t];
        }
        {
            std::vector<float> power(K, 0.f), around;
            for (int t = 1; t <= T; t++)
                for (int k = 0; k < K; k++) power[k] += std::norm(Y[t][k]);
            for (int k = 0; k < K; k++) {
                around.clear();
                for (int j = std::max(0, k - 48); j <= std::min(K - 1, k + 48); j++) if (!L_.isEmpty(j)) around.push_back(power[j]);
                if (around.size() < 8) { hot[k] = 0; continue; }
                // the lower third, so a wide interferer does not become what counts as normal. The factor is high because fading alone makes
                // some carriers several times stronger than others.
                std::nth_element(around.begin(), around.begin() + around.size() / 3, around.end());
                hot[k] = !L_.isEmpty(k) && power[k] > 7.f * around[around.size() / 3];
            }
        }
        // pilot estimates
        std::vector<cf> pre(K);
        for (int k = 0; k < K; k++) pre[k] = L_.isEmpty(k) ? cf(0, 0) : Y[0][k] / L_.preambleValue(k);
        std::complex<double> sl = 0;
        for (int k = 0; k + 1 < K; k++) if (!hot[k] && !hot[k + 1]) sl += std::complex<double>(pre[k + 1]) * std::conj(std::complex<double>(pre[k]));
        theta = std::arg(sl);
        auto unslope = [&](cf h, int k) { return h * cf((float)std::cos(-theta * k), (float)std::sin(-theta * k)); };
        // knots per carrier in time: (t, value, boost)
        struct Knot { int t; cf h; float b; };
        std::vector<std::vector<Knot>> kn(K);
        for (int k = 0; k < K; k++) if (!L_.isEmpty(k)) kn[k].push_back({0, unslope(pre[k], k), c.preambleBoost});
        for (int s = 0; s < T; s++)
            for (int k = 0; k < K; k++)
                if (L_.isPilot(s, k)) {
                    const cf p = L_.pilotValue(s, k);
                    kn[k].push_back({s + 1, unslope(Y[s + 1][k] / p, k), std::abs(p)});
                }
        // Phase of the knots over time, phi(t, k) = omega t + rho t (k - kc): omega is the carrier offset left (radians per symbol, at the
        // band centre), rho the change of the timing slope per symbol, which is the sampling clock error of the tuner (a few ppm to 50 ppm
        // moves the symbol start by 0.07 samples per symbol and so tilts the phase across the band by an amount that grows with time).
        // Least squares over the phase rate of every pair of neighbouring knots of a carrier, weighted by their magnitude.

        double sw = 0, swx = 0, swxx = 0, swr = 0, swxr = 0, nsum = 0, ncount = 0;
        for (int k = 0; k < K; k++)
            for (size_t i = 1; i < kn[k].size() && !hot[k]; i++) {
                const Knot &a = kn[k][i - 1], &b = kn[k][i];
                const cf d = b.h * std::conj(a.h);
                const double w = std::abs(d), x = k - kc, r = std::arg(d) / (b.t - a.t);
                sw += w; swx += w * x; swxx += w * x * x; swr += w * r; swxr += w * x * r;
            }
        const double det = sw * swxx - swx * swx;
        rho = det > 1e-12 ? (sw * swxr - swx * swr) / det : 0;
        omega = sw > 0 ? (swr - rho * swx) / sw : 0;   // radians per symbol
        resid = omega * c.fs / (2 * kPi * P);
        auto derot = [&](const Knot& kt, int k) { const double a = -(omega + rho * (k - kc)) * kt.t; return kt.h * cf((float)std::cos(a), (float)std::sin(a)); };
        for (int k = 0; k < K; k++)
            for (size_t i = 1; i < kn[k].size() && !hot[k]; i++) {
                const Knot &a = kn[k][i - 1], &b = kn[k][i];
                const cf dh = derot(b, k) - derot(a, k);
                nsum += std::norm(dh) / (1.0 / (a.b * a.b) + 1.0 / (b.b * b.b));
                ncount += 1;
            }
        sigma2 = std::max(ncount > 0 ? nsum / ncount : 1e-3, 1e-9);

        // time interpolation to every symbol at carriers with data-symbol pilots
        Hk.assign(T + 1, std::vector<cf>(K));
        known.assign(T + 1, std::vector<uint8_t>(K, 0));
        for (int k = 0; k < K; k++) {
            if (kn[k].size() < 2) continue;
            size_t seg = 0;
            for (int t = 1; t <= T; t++) {
                while (seg + 2 < kn[k].size() && kn[k][seg + 1].t < t) seg++;
                const Knot &a = kn[k][seg], &b = kn[k][seg + 1];
                const cf ha = derot(a, k), hb = derot(b, k);
                cf h;
                if (t <= a.t) h = ha;
                else if (t >= b.t) h = hb;
                else { const float u = (float)(t - a.t) / (float)(b.t - a.t); h = ha * (1.f - u) + hb * u; }
                // use the preamble knot only as an anchor when it is the sole neighbour on one side
                const double rot = (omega + rho * (k - kc)) * t;
                Hk[t][k] = h * cf((float)std::cos(rot), (float)std::sin(rot));
                known[t][k] = 1;
            }
        }
        if (std::abs(resid) < 0.4 || pass == 1) {
            flat.assign(K, {});
            for (int k = 0; k < K; k++) for (const Knot& n : kn[k]) flat[k].push_back({n.t, derot(n, k), n.b});
            break;
        }
        cfoHz += resid;   // second pass with the corrected offset
    }
    fr.residualCfoHz = (cfoHz - cfoIn) + resid;   // only the second pass's leftover was reported: the AFC never learnt the first correction
    // The window starts cpLen - cpLen / 4 samples before the useful part, which shows up as a constant slope: not a timing error.
    fr.timingSamples = -theta * c.fftSize / (2 * kPi) - (double)(c.cpLen - c.cpLen / 4);
    {
        const int step = c.pilotDx / c.pilotDy, n = (K - 1) / step + 1;   // the reference tones' grid; the tones at the edges may lie beside it
        const int L = std::min(n, kEchoLags);   // a wide signal could tell delays apart finer than echoPaths looks: a path would fall between its places
        fr.echoes.assign((size_t)L, cf(0, 0));
        const double turn = step * (theta + 2 * kPi * (c.cpLen - c.cpLen / 4) / c.fftSize);
        std::vector<cf> h((size_t)n);
        std::vector<float> re((size_t)n), im((size_t)n), taper((size_t)n);
        for (int i = 0; i < n; i++) { const float s = (float)std::sin(kPi * (i + 0.5) / n); taper[(size_t)i] = s * s; }   // a strong path must not look like weak ones beside it
        for (int t = 1; t <= T; t++) {
            for (int i = 0; i < n; i++) h[(size_t)i] = known[t][i * step] && !hot[i * step] ? Hk[t][i * step] * taper[(size_t)i] : cf(0, 0);
            for (int i = 0; i < n; i++) { re[(size_t)i] = h[(size_t)i].real(); im[(size_t)i] = h[(size_t)i].imag(); }
            for (int m = 0; m < L; m++) fr.echoes[(size_t)m] += lagProduct(re.data(), im.data(), n, m);
        }
        for (int m = 0; m < L; m++) {
            const double w = L < n ? std::cos(0.5 * kPi * m / L) : 1;   // cut off softly: no false paths beside a strong one
            fr.echoes[(size_t)m] *= cf(std::polar(w * w, turn * m)) / (float)T;
        }
    }

    H.assign(T + 1, std::vector<cf>(K));
    fit = ChannelFit();
    std::vector<EchoPath> paths;   // of this frame, in ms from its mean delay
    if (!fr.echoes.empty()) {
        paths = echoPaths(std::vector<std::complex<double>>(fr.echoes.begin(), fr.echoes.end()), 2 * kPi * (c.pilotDx / c.pilotDy) / c.fftSize);
        for (EchoPath& p : paths) p.at = (p.at - fr.timingSamples) * 1000 / c.fs;
    }
    fitted = fitChannel(flat, hot, T, L_.spacingHz() / 1000, paths, fit) && (!aid || fit.rate > kFastRate);   // the aided pass below averages over a few symbols: right for a slow channel
    // no fit: between the reference tones of each symbol, straight lines
    for (int t = 1; !fitted && t <= T; t++) {
        std::vector<int> kt;
        for (int k = 0; k < K; k++) if (known[t][k] && !hot[k]) kt.push_back(k);   // a jammed reference tone is bridged from its neighbours
        if (kt.empty()) for (int k = 0; k < K; k++) if (known[t][k]) kt.push_back(k);
        if (kt.empty()) continue;
        size_t seg = 0;
        Turning turn(0, theta);
        for (int k = 0; k < K; k++) {
            cf h;
            if (k <= kt.front()) h = Hk[t][kt.front()];
            else if (k >= kt.back()) h = Hk[t][kt.back()];
            else {
                while (seg + 1 < kt.size() && kt[seg + 1] < k) seg++;
                const int k0 = kt[seg], k1 = kt[seg + 1];
                const float u = (float)(k - k0) / (float)(k1 - k0);
                h = Hk[t][k0] * (1.f - u) + Hk[t][k1] * u;
            }
            H[t][k] = h * turn();
        }
    }
    if (fitted) {
        std::vector<std::vector<cf>> rot(T + 1, std::vector<cf>(K)), seen(T + 1, std::vector<cf>(K));
        std::vector<std::vector<float>> w(T + 1, std::vector<float>(K, 0.f));
        for (int t = 0; t <= T; t++) {   // the angle theta k + (omega + rho (k - kc)) t
            Turning turn((omega - rho * kc) * t, theta + rho * t);
            for (int k = 0; k < K; k++) rot[t][k] = turn();
        }
        auto know = [&](int t, int k, cf x) { if (!hot[k]) { w[t][k] = std::norm(x); seen[t][k] = Y[t][k] / x * std::conj(rot[t][k]); } };
        float preambleWeight = 0, preambleGain = 1;
        auto pilots = [&] {
            for (int k = 0; k < K; k++) if (!L_.isEmpty(k)) { know(0, k, L_.preambleValue(k) * preambleGain); w[0][k] *= preambleWeight; }
            for (int s = 0; s < T; s++) for (int k = 0; k < K; k++) if (L_.isPilot(s, k)) know(s + 1, k, L_.pilotValue(s, k));
        };
        pilots();
        fit.solve(seen, w);
        {   // The preamble is clipped harder than the rest, which makes it weaker and less exact: measured against what the other symbols say of it.
            double up = 0, down = 0, e0 = 0, n0 = 0, e1 = 0, n1 = 0;
            for (int k = 0; k < K; k++)
                if (!L_.isEmpty(k) && !hot[k]) { up += (seen[0][k] * std::conj(fit.H[0][k])).real(); down += std::norm(fit.H[0][k]); }
            if (up > 0.5 * down && up < 2 * down) preambleGain = (float)(up / down);
            for (int t = 0; t <= T; t++)
                for (int k = 0; k < K; k++) {
                    if (t ? w[t][k] <= 0 : L_.isEmpty(k) || hot[k]) continue;
                    const cf x = t ? cf(std::sqrt(w[t][k]), 0) : L_.preambleValue(k);
                    (t ? e1 : e0) += std::norm(x) * std::norm(seen[t][k] - fit.H[t][k] * (t ? 1.f : preambleGain));
                    (t ? n1 : n0) += 1;
                }
            preambleWeight = e0 > 0 && n0 > 0 && n1 > 0 ? (float)std::min(1.0, e1 / n1 / (e0 / n0)) : 0.f;
            if (n1 > 0) fit.noise = std::max(fit.noise, e1 / n1);   // along the symbols alone a very fast channel and noise look the same: what does not agree between carriers is noise
            // Another signal's reference tones look like a channel that changes as fast and echoes as long as can be, which has room for as many values as there
            // are tones: it goes through all of them and leaves no noise. Such a fit says nothing: all of their power is noise, and no signal was heard.
            foreign = fit.freedom > kMostFreedom * n1;
            if (foreign) fit.noise = std::max(fit.noise, fit.power);
            pilots();
            fit.solve(seen, w);
        }
        // A channel that changes fast: the cells whose point is clear are reference tones too, and what the change within a symbol leaks from every
        // carrier into the others is taken away (first order: the channel moves in a straight line during a symbol).
        const std::vector<std::vector<cf>> Y0 = Y;
        // Not with another signal's reference tones or noise, which this would fit itself to: the SNR is that of the reference tones alone.
        double heard = 0, count0 = 0;
        for (const auto& c0 : cells) if (!hot[c0.car]) { heard += std::norm(fit.H[c0.sym + 1][c0.car]); count0++; }
        fitSnr = heard / std::max(count0, 1.0) / std::max(fit.noise, 1e-9);
        if (foreign) fitSnr = std::min(fitSnr, 0.01);
        for (int more = 0; fitSnr > kClearSnr && fit.rate > kFastRate && more < kFastRounds; more++) {
            std::vector<std::vector<cf>> X(T + 1, std::vector<cf>(K));
            for (int s = 0; s < T; s++) for (int k = 0; k < K; k++) if (L_.isPilot(s, k)) X[s + 1][k] = L_.pilotValue(s, k);
            for (size_t j = 0; j < cells.size(); j++) {
                const int t = cells[j].sym + 1, k = cells[j].car;
                if (aid && aid->cells && aid->known && (*aid->known)[j]) { X[t][k] = (*aid->cells)[j]; w[t][k] = 1; continue; }
                const cf h = fit.H[t][k] * rot[t][k];
                if (std::norm(h) < 1e-20f) continue;
                const cf x = nearest(j, Y[t][k] / h);
                X[t][k] = x;
                w[t][k] = 0;
                // of the power of a cell, the part that is not noise; a point that the cell misses by far more than the noise does not count
                if (std::norm(Y[t][k] - h * x) < 4 * (fit.noise + fit.error) && std::norm(h) > kClear * (fit.noise + fit.error)) know(t, k, x);
            }
            std::vector<cf> a(c.fftSize);
            double left = 0, count = 0;
            for (int t = 1; t <= T; t++) {
                std::fill(a.begin(), a.end(), cf(0, 0));
                for (int k = 0; k < K; k++) a[k] = fit.dH[t][k] * rot[t][k] * X[t][k];
                fft(a, true);
                for (int i = 0; i < c.fftSize; i++) a[i] *= ((float)i - 0.5f * (c.fftSize - 1)) / ((float)P * c.fftSize);
                fft(a, false);
                for (int k = 0; k < K; k++) Y[t][k] = Y0[t][k] - a[k];
            }
            pilots();
            for (size_t j = 0; j < cells.size(); j++) { const int t = cells[j].sym + 1, k = cells[j].car; if (w[t][k] > 0) know(t, k, X[t][k]); }
            fit.solve(seen, w);
            for (int s = 0; s < T; s++)   // the noise that is left, at the reference tones
                for (int k = 0; k < K; k++)
                    if (L_.isPilot(s, k) && !hot[k]) { left += std::norm(Y[s + 1][k] - fit.H[s + 1][k] * rot[s + 1][k] * L_.pilotValue(s, k)); count++; }
            if (count > 0) fit.noise = std::min(fit.noise, 1.1 * left / count);
        }
        sigma2 = std::max(fit.noise, 1e-9);
        for (int t = 1; t <= T; t++) for (int k = 0; k < K; k++) H[t][k] = fit.H[t][k] * rot[t][k];
    } else if (!aid) smoothEstimate(Y, H, hot, theta, omega, rho);
    if (!fitted && aid && aid->cells && aid->known) {
        // raw estimates at pilots and known data cells, with the slope and the per symbol rotation removed so they are smooth
        std::vector<std::vector<cf>> D(T + 1, std::vector<cf>(K, cf(0, 0)));
        std::vector<std::vector<float>> W(T + 1, std::vector<float>(K, 0.f));
        auto put = [&](int t, int k, cf x, float w) {
            const double a = -(theta * k + (omega + rho * (k - kc)) * t);
            D[t][k] = Y[t][k] / x * cf((float)std::cos(a), (float)std::sin(a));
            W[t][k] = hot[k] ? 0.f : w;
        };
        for (int s = 0; s < T; s++)
            for (int k = 0; k < K; k++)
                if (L_.isPilot(s, k)) { const cf p = L_.pilotValue(s, k); put(s + 1, k, p, std::norm(p)); }
        for (size_t j = 0; j < cells.size(); j++)
            if ((*aid->known)[j]) put(cells[j].sym + 1, cells[j].car, (*aid->cells)[j], 1.f);
        const int th = aid->timeHalf, fh = aid->freqHalf;
        std::vector<std::vector<cf>> H2(T + 1, std::vector<cf>(K));
        for (int t = 1; t <= T; t++)
            for (int k = 0; k < K; k++) {
                cf acc(0, 0);
                float ws = 0;
                for (int dt = -th; dt <= th; dt++) {
                    const int tt = t + dt;
                    if (tt < 1 || tt > T) continue;
                    for (int dk = -fh; dk <= fh; dk++) {
                        const int kk = k + dk;
                        if (kk < 0 || kk >= K || W[tt][kk] <= 0) continue;
                        const float w = W[tt][kk] * (float)((th + 1 - std::abs(dt)) * (fh + 1 - std::abs(dk)));
                        acc += D[tt][kk] * w;
                        ws += w;
                    }
                }
                if (ws > 0) {
                    const double a = theta * k + (omega + rho * (k - kc)) * t;
                    H2[t][k] = acc / ws * cf((float)std::cos(a), (float)std::sin(a));
                } else H2[t][k] = H[t][k];
            }
        H = H2;
        // noise of the refined estimate: residual of the raw estimates against the smooth ones
        double ns = 0, nc = 0;
        for (size_t j = 0; j < cells.size(); j++)
            if ((*aid->known)[j] && !hot[cells[j].car]) {
                const int t = cells[j].sym + 1, k = cells[j].car;
                ns += std::norm(Y[t][k] - H[t][k] * (*aid->cells)[j]);
                nc += 1;
            }
        if (nc > 20 && !aid->keepNoise) sigma2 = std::max(ns / nc * 1.1, 1e-9);
    }
    if (rxDebugOff("KAALM_RX_NOCPE")) break;
    {   // the common angle of each symbol against the estimate
        std::vector<std::complex<double>> acc(T + 1, 0.0);
        for (int s = 0; s < T; s++)
            for (int k = 0; k < K; k++)
                if (!hot[k] && L_.isPilot(s, k)) acc[s + 1] += std::complex<double>(Y[s + 1][k] * std::conj(H[s + 1][k] * L_.pilotValue(s, k)));
        for (size_t j = 0; j < cells.size(); j++) {
            const int t = cells[j].sym + 1, k = cells[j].car;
            if (hot[k] || std::norm(H[t][k]) < 1e-20f) continue;
            const cf x = Y[t][k] / H[t][k];
            acc[t] += std::complex<double>(Y[t][k] * std::conj(H[t][k] * nearest(j, x)));
        }
        double worst = 0;
        std::vector<cf> rot(T + 1, cf(1, 0));
        for (int t = 1; t <= T; t++) {
            if (std::abs(acc[t]) <= 0) continue;
            const std::complex<double> r = acc[t] / std::abs(acc[t]);
            rot[t] = cf((float)r.real(), (float)r.imag());
            worst = std::max(worst, std::abs(std::arg(r)));
        }
        if (round + 1 < kPhaseRounds && worst > 0.05) {   // a clean signal (under 3 degrees everywhere) is not estimated twice
            for (int t = 1; t <= T; t++) cpe[t] *= std::conj(rot[t]);
            continue;
        }
        for (int t = 1; t <= T; t++) for (int k = 0; k < K; k++) H[t][k] *= rot[t];
        break;
    }
    }
    fr.llr.assign(L_.bitsPerFrame(), 0.f);
    fr.eqCells.resize(cells.size());
    fr.cellNoiseVar.resize(cells.size());
    // Interference: a carrier that something else sits on misses its constellation points by far more than the others do. Its cells get that
    // much more noise, so the error correction leans on the clean carriers instead of believing the damaged ones.
    std::vector<float> extra(K, 0.f), extraT(T + 1, 0.f);
    {
        std::vector<float> err(K, 0.f), errT(T + 1, 0.f);
        std::vector<int> num(K, 0), numT(T + 1, 0);
        for (size_t j = 0; j < cells.size(); j++) {
            const int t = cells[j].sym + 1, k = cells[j].car;
            const cf h = H[t][k], x = Y[t][k] / h;
            const float e = std::norm(Y[t][k] - h * nearest(j, x));
            err[k] += e; num[k]++;
            if (!hot[k]) { errT[t] += e; numT[t]++; }
        }
        // The same along time: a symbol a burst still got through (one too weak to blank) misses its points on every carrier.
        if (!rxDebugOff("KAALM_RX_NOBURST")) {
            std::vector<float> st;
            for (int t = 1; t <= T; t++) if (numT[t]) { errT[t] /= (float)numT[t]; st.push_back(errT[t]); }
            if (st.size() >= 8) {
                std::nth_element(st.begin(), st.begin() + st.size() / 2, st.end());
                const float typical = st[st.size() / 2];
                for (int t = 1; t <= T; t++) if (numT[t] && errT[t] > 3.f * typical) extraT[t] = 2.f * (errT[t] - typical);
            }
        }
        std::vector<float> sorted;
        for (int k = 0; k < K; k++) if (num[k]) { err[k] /= (float)num[k]; sorted.push_back(err[k]); }
        if (sorted.size() >= 8) {
            std::nth_element(sorted.begin(), sorted.begin() + sorted.size() / 2, sorted.end());
            const float typical = sorted[sorted.size() / 2];
            for (int k = 0; k < K; k++) if (num[k] && err[k] > 4.f * typical) extra[k] = 2.f * (err[k] - typical);
        }
    }
    double pw = 0;
    for (size_t j = 0; j < cells.size(); j++) {
        const int t = cells[j].sym + 1, k = cells[j].car;
        const cf h = H[t][k];
        const float h2 = std::max(std::norm(h), 1e-12f);
        const cf x = Y[t][k] / h;
        fr.eqCells[j] = x;
        fr.cellNoiseVar[j] = ((fitted ? (float)(sigma2 * 1.25 + fit.error) : (float)(sigma2 * 1.25)) + extra[k] + extraT[t]) / h2;
        if (c.rings64 && !L_.isRobust(j)) ringDemap(x, fr.cellNoiseVar[j], &fr.llr[L_.cellBit0(j)]);
        else qamDemap(x, fr.cellNoiseVar[j], L_.cellBits(j), &fr.llr[L_.cellBit0(j)], c.shaped64);
        pw += h2;
    }
    fr.snrDb = (float)(10 * std::log10(std::max(pw / std::max<size_t>(cells.size(), 1), 1e-20) / sigma2));
    if (fitted) fr.snrDb = (float)(10 * std::log10(std::max(fitSnr, 1e-20)));
    return fr;
}

}  // namespace dect2::kaalm
