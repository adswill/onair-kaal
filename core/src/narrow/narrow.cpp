// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
#include "dect2/narrow/narrow.h"
#include "dect2/kaalm/ldpc_long.h"
#include "dect2/narrow/textpack.h"
#include <memory>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif

namespace dect2::narrow {
namespace {
constexpr double kPi = 3.14159265358979323846;

const Params kParams[kProfiles] = {
    {"Ultra weak", 50, 0.5, 1, 8, 64, 16, 8, 36, 40, 2, 1, 0, 0, 0, 0},
    {"Balanced", 300, 0.5, 1, 6, 128, 16, 8, 32, 150, 2, 16, 64, 3, 3, 6},
    {"Fast", 2000, 0.25, 2, 8, 256, 8, 8, 96, 300, 2, 32, 192, 6, 6, 10},
};
inline int idx(Profile p) { return (int)p; }

struct Xs {
    uint32_t s;
    uint32_t next() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
};

// Fibonacci LFSR of n bits, one bit per call: s[t+n] = xor of s[t+i] for the bits i set in mask (the polynomial x^n + sum x^i, primitive)
struct Lfsr {
    uint32_t r;
    int n;
    uint32_t mask;
    int next() {
        const int out = (int)(r & 1);
        const uint32_t fb = (uint32_t)__builtin_parity(r & mask);
        r = (r >> 1) | (fb << (n - 1));
        return out;
    }
};

struct Layout {
    int N = 0;
    std::vector<int> pilotAt, dataAt;
    std::vector<int> blockStart;   // training blocks: where each starts
};
std::mutex gMu;
int fullZ(Profile p) { return kParams[idx(p)].ldpcZ; }
int realZ(Profile p, int Z) { return Z <= 0 ? fullZ(p) : Z; }
const Layout& layout(Profile p, int Z = 0) {
    Z = realZ(p, Z);
    static std::map<std::pair<int, int>, std::unique_ptr<Layout>> cache;
    std::lock_guard<std::mutex> lk(gMu);
    auto& slot = cache[{idx(p), Z}];
    if (!slot) {
        slot = std::make_unique<Layout>();
        Layout& l = *slot;
        const Params& q = kParams[idx(p)];
        const int nd = 24 * Z / q.bps;
        if (q.train > 1) {   // [block] run [block] run ... [block]
            int k = 0;
            for (int d = 0; ; ) {
                l.blockStart.push_back(k);
                for (int i = 0; i < q.train; i++) l.pilotAt.push_back(k++);
                if (d >= nd) break;
                for (int i = 0; i < q.run && d < nd; i++, d++) l.dataAt.push_back(k++);
            }
            l.N = k;
        } else {
            l.pilotAt.push_back(0); int k = 1;
            for (int d = 0; d < nd;) { for (int i = 0; i < q.pilotEvery - 1 && d < nd; i++, d++) l.dataAt.push_back(k++); l.pilotAt.push_back(k++); }
            l.N = k;
        }
    }
    return *slot;
}

const kaalm::LdpcLong& ldpc(Profile p, int Z = 0) {
    Z = realZ(p, Z);
    static std::map<std::pair<int, int>, std::shared_ptr<const kaalm::LdpcLong>> cache;
    std::lock_guard<std::mutex> lk(gMu);
    auto& slot = cache[{idx(p), Z}];
    if (!slot) slot = std::make_shared<kaalm::LdpcLong>(kParams[idx(p)].ldpcKb, Z, 1u);
    return *slot;
}
}  // namespace

const Params& params(Profile p) { return kParams[idx(p)]; }
double widthHz(Profile p) { return params(p).rs * (1 + params(p).alpha); }
namespace {
// frame length classes: the codeword is 24 Z bits, Z from this list; the last is the full (multi-frame) class
const std::vector<int> kClasses[kProfiles] = {
    {10, 12, 14, 17, 20, 24, 29, 36},
    {10, 12, 14, 17, 20, 24, 32},
    {10, 12, 14, 17, 20, 24, 32, 48, 64, 96},
};
}  // namespace
const std::vector<int>& classes(Profile p) { return kClasses[idx(p)]; }
bool isShortClass(Profile p, int Z) { return realZ(p, Z) != fullZ(p); }
int frameInfoBytes(Profile p, int Z) { return params(p).ldpcKb * realZ(p, Z) / 8; }
int framePayloadBytes(Profile p, int Z) { return frameInfoBytes(p, Z) - (isShortClass(p, Z) ? 2 : 3); }
int frameSymbols(Profile p, int Z) { return layout(p, Z).N; }
int classFor(Profile p, const uint8_t* d, size_t n) {
    if (n > 0 && d[n - 1] == 0) return fullZ(p);     // trailing zeros do not survive a short frame
    for (int Z : kClasses[idx(p)]) if (Z != fullZ(p) && (size_t)(Z - 2) >= n) return Z;
    return fullZ(p);
}
int classFor(Profile p, const std::vector<uint8_t>& d) { return classFor(p, d.data(), d.size()); }
int framesFor(Profile p, const std::vector<uint8_t>& d) {
    const int Z = classFor(p, d);
    if (isShortClass(p, Z)) return 1;
    return (int)((d.size() + 1 + framePayloadBytes(p, Z) - 1) / framePayloadBytes(p, Z));
}
double burstSeconds(Profile p, const std::vector<uint8_t>& d) {
    return (double)(8 + params(p).preamble + (long)framesFor(p, d) * frameSymbols(p, classFor(p, d))) / params(p).rs;
}

uint16_t crc16(const uint8_t* p, size_t n) {
    uint16_t c = 0xFFFF;
    for (size_t i = 0; i < n; i++) {
        c ^= (uint16_t)(p[i] << 8);
        for (int b = 0; b < 8; b++) c = (c & 0x8000) ? (uint16_t)((c << 1) ^ 0x1021) : (uint16_t)(c << 1);
    }
    return c;
}
uint8_t whiten(int i) {
    static const std::vector<uint8_t> w = [] {
        Lfsr l{0xACE1u, 16, 0xA011u};   // x^16 + x^15 + x^13 + x^4 + 1
        std::vector<uint8_t> v(8192);
        for (auto& b : v) b = (uint8_t)l.next();
        return v;
    }();
    return w[(size_t)i % w.size()];
}
// the training block of a profile (fixed, picked for a well-conditioned least-squares channel estimate)
static const std::vector<float>& trainSeq(Profile p) {
    static const std::vector<float> a = [] {
        std::vector<float> v(32);
        for (int i = 0; i < 32; i++) v[(size_t)i] = ((0x363EEB73u >> i) & 1) ? -1.f : 1.f;
        return v;
    }();
    static const std::vector<float> b = [] {
        std::vector<float> v(16);
        for (int i = 0; i < 16; i++) v[(size_t)i] = ((0x00002476u >> i) & 1) ? -1.f : 1.f;
        return v;
    }();
    return p == Profile::Fast ? a : b;
}
float pilotSign(int j) {
    static const std::vector<float> w = [] {
        Lfsr l{0x1D2Bu, 15, 0x4001u};   // x^15 + x^14 + 1
        std::vector<float> v(2048);
        for (auto& b : v) b = l.next() ? -1.f : 1.f;
        return v;
    }();
    return w[(size_t)j % w.size()];
}
const std::vector<int>& interleaver(Profile p, int Z) {
    Z = realZ(p, Z);
    static std::map<std::pair<int, int>, std::unique_ptr<std::vector<int>>> cache;
    std::lock_guard<std::mutex> lk(gMu);
    auto& slot = cache[{idx(p), Z}];
    if (!slot) {
        const int n = 24 * Z;
        slot = std::make_unique<std::vector<int>>((size_t)n);
        std::vector<int>& a = *slot;
        for (int i = 0; i < n; i++) a[(size_t)i] = i;
        const uint32_t seeds[kProfiles] = {0x9E3779B1u, 0x7F4A7C15u, 0x2545F491u};
        Xs r{seeds[idx(p)] ^ ((uint32_t)Z * 0x85EBCA6Bu)};
        if (r.s == 0) r.s = 1;
        for (int i = n - 1; i > 0; i--) std::swap(a[(size_t)i], a[(size_t)(r.next() % (uint32_t)(i + 1))]);
    }
    return *slot;
}
std::vector<float> preambleSymbols(Profile p) {
    Lfsr l = p == Profile::Ultra ? Lfsr{1, 7, 0x41u} : p == Profile::Balanced ? Lfsr{1, 7, 0x09u} : Lfsr{1, 8, 0x1Du};   // x^7+x^6+1, x^7+x^3+1, x^8+x^4+x^3+x^2+1
    const int period = p == Profile::Fast ? 255 : 127;
    std::vector<float> m(period);
    for (auto& b : m) b = l.next() ? -1.f : 1.f;
    std::vector<float> s(params(p).preamble);
    for (size_t i = 0; i < s.size(); i++) s[i] = m[i % period];
    return s;
}

double rrc(double t, double a) {
    if (std::fabs(t) < 1e-9) return 1 - a + 4 * a / kPi;
    if (std::fabs(std::fabs(t) - 1 / (4 * a)) < 1e-9)
        return a / std::sqrt(2.0) * ((1 + 2 / kPi) * std::sin(kPi / (4 * a)) + (1 - 2 / kPi) * std::cos(kPi / (4 * a)));
    const double u = 4 * a * t;
    return (std::sin(kPi * t * (1 - a)) + u * std::cos(kPi * t * (1 + a))) / (kPi * t * (1 - u * u));
}

// ---------------------------------------------------------------- transmitter
std::vector<std::vector<uint8_t>> frames(Profile p, const std::vector<uint8_t>& data) {
    const int Z = classFor(p, data);
    const int ib = frameInfoBytes(p, Z);
    std::vector<std::vector<uint8_t>> out;
    if (isShortClass(p, Z)) {   // one frame: [data, zero padded][CRC-16]
        std::vector<uint8_t> b((size_t)ib);
        std::copy(data.begin(), data.end(), b.begin());
        const uint16_t c = crc16(b.data(), (size_t)ib - 2);
        b[(size_t)ib - 2] = (uint8_t)(c >> 8);
        b[(size_t)ib - 1] = (uint8_t)c;
        out.push_back(std::move(b));
        return out;
    }
    const int pb = framePayloadBytes(p, Z);
    std::vector<uint8_t> d = data;
    d.push_back(0x80);
    while (d.size() % (size_t)pb) d.push_back(0);
    const size_t nf = d.size() / (size_t)pb;
    if (nf > 128) return out;
    for (size_t f = 0; f < nf; f++) {
        std::vector<uint8_t> b((size_t)ib);
        b[0] = (uint8_t)(f | (f + 1 == nf ? 0x80 : 0));
        std::copy(d.begin() + (long)(f * pb), d.begin() + (long)((f + 1) * pb), b.begin() + 1);
        const uint16_t c = crc16(b.data(), (size_t)ib - 2);
        b[(size_t)ib - 2] = (uint8_t)(c >> 8);
        b[(size_t)ib - 1] = (uint8_t)c;
        out.push_back(std::move(b));
    }
    return out;
}

static std::vector<cf> frameSymbolsOf(Profile p, int Z, const std::vector<uint8_t>& info) {
    const Params& q = params(p);
    const kaalm::LdpcLong& code = ldpc(p, Z);
    const int k = code.k(), n = code.n();
    std::vector<uint8_t> bits((size_t)k), cw((size_t)n);
    for (int i = 0; i < k; i++) bits[(size_t)i] = (uint8_t)(((info[(size_t)i / 8] >> (7 - i % 8)) & 1) ^ whiten(i));
    code.encode(bits.data(), cw.data());
    const std::vector<int>& perm = interleaver(p, Z);
    std::vector<uint8_t> tx((size_t)n);
    for (int i = 0; i < n; i++) tx[(size_t)i] = cw[(size_t)perm[(size_t)i]];
    const Layout& L = layout(p, Z);
    std::vector<cf> s((size_t)L.N);
    for (size_t j = 0; j < L.pilotAt.size(); j++) s[(size_t)L.pilotAt[j]] = cf(q.train > 1 ? trainSeq(p)[j % (size_t)q.train] : pilotSign((int)j), 0);
    const float r2 = 0.70710678f;
    for (size_t i = 0; i < L.dataAt.size(); i++) {
        if (q.bps == 1) s[(size_t)L.dataAt[i]] = cf(1.f - 2.f * tx[i], 0);
        else s[(size_t)L.dataAt[i]] = cf((1.f - 2.f * tx[2 * i]) * r2, (1.f - 2.f * tx[2 * i + 1]) * r2);
    }
    return s;
}

std::vector<cf> modulate(Profile p, const std::vector<uint8_t>& data) {
    const Params& q = params(p);
    const auto fr = frames(p, data);
    if (fr.empty()) return {};
    std::vector<cf> sym;
    for (float v : preambleSymbols(p)) sym.push_back(cf(v, 0));
    const int Zc = classFor(p, data);
    for (const auto& f : fr) { const auto s = frameSymbolsOf(p, Zc, f); sym.insert(sym.end(), s.begin(), s.end()); }
    const int sps = (int)std::lround(kFsAir / q.rs), span = 4;
    std::vector<float> H((size_t)(2 * span * sps + 1));
    for (int i = -span * sps; i <= span * sps; i++) H[(size_t)(i + span * sps)] = (float)rrc((double)i / sps, q.alpha);
    std::vector<cf> out((sym.size() + 8) * (size_t)sps);
    for (size_t k = 0; k < sym.size(); k++) {
        const long c = (long)(k + 4) * sps;
        for (int i = -span * sps; i <= span * sps; i++) out[(size_t)(c + i)] += sym[k] * H[(size_t)(i + span * sps)];
    }
    return out;
}

std::vector<cf> modulateText(Profile p, const std::string& text) { return modulate(p, packText(text)); }
bool messageText(const std::vector<uint8_t>& data, std::string& text) {
    if (unpackText(data, text)) return true;
    text.assign(data.begin(), data.end());
    return false;
}

// ---------------------------------------------------------------- receiver
namespace {

// complex input at 48 kHz -> every D-th output of a real low-pass FIR; output j is centred on input sample j D
struct Decim {
    int D = 1, M = 0;
    std::vector<float> h;
    std::vector<cf> buf;
    long base = 0, nextJ = 0;
    void design(int d, double passHz, double stopHz) {
        D = d;
        const double fc = 0.5 * kFsAir / D, tw = stopHz - passHz;
        M = (int)std::ceil(5.5 * kFsAir / tw / 2);
        h.assign((size_t)(2 * M + 1), 0.f);
        double sum = 0;
        for (int i = -M; i <= M; i++) {
            const double x = 2 * fc / kFsAir * i;
            const double s = i == 0 ? 1.0 : std::sin(kPi * x) / (kPi * x);
            const double w = 0.42 + 0.5 * std::cos(kPi * i / (M + 1)) + 0.08 * std::cos(2 * kPi * i / (M + 1));
            h[(size_t)(i + M)] = (float)(s * w);
            sum += s * w;
        }
        for (auto& v : h) v = (float)(v / sum);
        start();
    }
    void start() { buf.assign((size_t)M, cf(0, 0)); base = -M; nextJ = 0; }
    void reset(long inIndex) { buf.clear(); base = inIndex; nextJ = (inIndex + M + D - 1) / D; }
    // one output: the 2M+1 taps against the samples p[0..2M]. NEON: eight independent partial sums (the plain loop is one long dependent chain of adds)
    cf dot(const cf* p) const {
        const int n = 2 * M + 1;
        int i = 0;
        float re = 0, im = 0;
#if defined(__ARM_NEON)
        float32x4_t ar0 = vdupq_n_f32(0), ai0 = ar0, ar1 = ar0, ai1 = ar0;
        const float* hp = h.data();
        const float* xp = reinterpret_cast<const float*>(p);
        for (; i + 8 <= n; i += 8) {
            const float32x4x2_t a = vld2q_f32(xp + 2 * i), b = vld2q_f32(xp + 2 * i + 8);
            const float32x4_t h0 = vld1q_f32(hp + i), h1 = vld1q_f32(hp + i + 4);
            ar0 = vfmaq_f32(ar0, h0, a.val[0]); ai0 = vfmaq_f32(ai0, h0, a.val[1]);
            ar1 = vfmaq_f32(ar1, h1, b.val[0]); ai1 = vfmaq_f32(ai1, h1, b.val[1]);
        }
        re = vaddvq_f32(vaddq_f32(ar0, ar1)); im = vaddvq_f32(vaddq_f32(ai0, ai1));
#endif
        for (; i < n; i++) { re += h[(size_t)i] * p[i].real(); im += h[(size_t)i] * p[i].imag(); }
        return cf(re, im);
    }
    void process(const cf* in, size_t n, std::vector<cf>& out) {
        buf.insert(buf.end(), in, in + n);
        while (nextJ * D + M < base + (long)buf.size()) {
            const cf* p = &buf[(size_t)(nextJ * D - M - base)];
            out.push_back(dot(p));
            nextJ++;
        }
        const long keep = nextJ * D - M;
        if (keep > base && keep - base < (long)buf.size()) { buf.erase(buf.begin(), buf.begin() + (keep - base)); base = keep; }
    }
};

// A small in-place radix-2 FFT (forward, e^{-j}) with its tables: only for the block scores of the preamble search below.
struct SmallFft {
    int n = 0;
    std::vector<cf> tw;
    std::vector<int> rev;
    std::vector<float> st;           // NEON: per stage (len >= 4) the twiddles as (wr, wr) and (-wi, wi) pairs, so one vector op does two butterflies
    explicit SmallFft(int N) : n(N), tw((size_t)N / 2), rev((size_t)N) {
        int lg = 0;
        while ((1 << lg) < N) lg++;
        for (int len = 4; len <= N; len <<= 1) {
            const int half = len / 2, step = N / len;
            for (int j = 0; j < half; j += 2) {
                float wr[2], wi[2];
                for (int k = 0; k < 2; k++) { const double a = 2 * kPi * (j + k) * step / N; wr[k] = (float)std::cos(a); wi[k] = (float)-std::sin(a); }
                st.push_back(wr[0]); st.push_back(wr[0]); st.push_back(wr[1]); st.push_back(wr[1]);
                st.push_back(-wi[0]); st.push_back(wi[0]); st.push_back(-wi[1]); st.push_back(wi[1]);
            }
        }
        for (int i = 0; i < N / 2; i++) tw[(size_t)i] = cf((float)std::cos(2 * kPi * i / N), (float)-std::sin(2 * kPi * i / N));
        for (int i = 0; i < N; i++) { int r = 0; for (int b = 0; b < lg; b++) if (i & (1 << b)) r |= 1 << (lg - 1 - b); rev[(size_t)i] = r; }
    }
    int size() const { return n; }
    void forward(cf* x) const {
        for (int i = 0; i < n; i++) if (i < rev[(size_t)i]) std::swap(x[i], x[rev[(size_t)i]]);
        int len = 2;
#if defined(__ARM_NEON)
        if (n >= 4) {
            for (int i = 0; i < n; i += 2) { const cf a = x[i], b = x[i + 1]; x[i] = a + b; x[i + 1] = a - b; }
            const float* s = st.data();
            float* xf = reinterpret_cast<float*>(x);
            for (len = 4; len <= n; len <<= 1) {
                const int half = len / 2;
                for (int i = 0; i < n; i += len)
                    for (int j = 0; j < half; j += 2) {
                        const float32x4_t a = vld1q_f32(xf + 2 * (i + j)), b = vld1q_f32(xf + 2 * (i + j + half));
                        const float32x4_t wr = vld1q_f32(s + 4 * j), wi = vld1q_f32(s + 4 * j + 4);
                        const float32x4_t t = vaddq_f32(vmulq_f32(b, wr), vmulq_f32(vrev64q_f32(b), wi));
                        vst1q_f32(xf + 2 * (i + j), vaddq_f32(a, t));
                        vst1q_f32(xf + 2 * (i + j + half), vsubq_f32(a, t));
                    }
                s += 4 * half;
            }
            return;
        }
#endif
        for (; len <= n; len <<= 1) {
            const int half = len / 2, step = n / len;
            for (int i = 0; i < n; i += len)
                for (int j = 0; j < half; j++) {
                    const cf w = tw[(size_t)(j * step)], a = x[i + j], b = x[i + j + half];
                    const cf t(b.real() * w.real() - b.imag() * w.imag(), b.real() * w.imag() + b.imag() * w.real());
                    x[i + j] = a + t; x[i + j + half] = a - t;
                }
        }
    }
};

struct Prx {
    Profile pr;
    const Params* P;
    int D;
    Decim dec;
    std::vector<cf> x;           // decimated stream, 4 samples per symbol
    long xBase = 0;
    long nextPos = 0;
    // preamble search
    int L = 0, NB = 0, nF = 0;
    std::vector<cf> w;
    std::vector<double> fHz;
    std::unique_ptr<SmallFft> fft;               // many frequencies: all rotation scores of a block from one FFT (see scoreAll)
    std::vector<cf> ph, fb;
    std::vector<double> allT;
    std::vector<std::vector<float>> rotR, rotI;   // the rotations as separate real / imaginary arrays (the score loop vectorises that way)
    std::vector<float> wrot;                      // few frequencies on NEON: template times rotation, one interleaved complex array per frequency (scoreFew)
    double fStep = 0, thr = 0;
    struct Cand { bool valid = false; long tau = 0; int fi = 0; double T = 0; } cand;
    std::vector<float> ur, ui;
    std::vector<double> eb;

    explicit Prx(Profile p) : pr(p), P(&params(p)) {
        const double rs = P->rs;
        D = (int)std::lround(kFsAir / (kSps * rs));
        const double pass = rs * (1 + P->alpha) / 2 + P->searchHz;
        dec.design(D, pass, kSps * rs - pass);
        const std::vector<float> a = preambleSymbols(p);
        L = kSps * P->preamble;
        NB = P->preamble / P->block;
        w.assign((size_t)L, cf(0, 0));
        for (int n = 0; n < L; n++) {
            const double t = n / (double)kSps;
            float s = 0;
            for (int k = std::max(0, (int)std::ceil(t - 4)); k <= std::min(P->preamble - 1, (int)std::floor(t + 4)); k++) s += a[(size_t)k] * (float)rrc(t - k, P->alpha);
            w[(size_t)n] = cf(s, 0);
        }
        fStep = rs / (2.0 * P->block);
        for (double f = -P->searchHz; f <= P->searchHz + 1e-9; f += fStep) fHz.push_back(f);
        nF = (int)fHz.size();
        rotR.resize((size_t)nF); rotI.resize((size_t)nF);
        const double fs = kSps * rs;
        for (int i = 0; i < nF; i++) {
            rotR[(size_t)i].resize((size_t)L); rotI[(size_t)i].resize((size_t)L);
            for (int n = 0; n < L; n++) { rotR[(size_t)i][(size_t)n] = (float)std::cos(2 * kPi * fHz[(size_t)i] * n / fs); rotI[(size_t)i][(size_t)n] = (float)-std::sin(2 * kPi * fHz[(size_t)i] * n / fs); }
        }
        {   // the grid is (i - a) bins of an N-point DFT of a block (N = 8 block, bins fStep apart): one FFT of the block scores every rotation
            const int N = 8 * P->block;
            const double a = P->searchHz / fStep;
            if (nF > 16 && (N & (N - 1)) == 0 && kSps * P->block * 2 <= N && nF < N && std::fabs(fStep * N - kSps * P->rs) < 1e-6) {   // the grid really is N-point DFT bins (few frequencies: the direct sum is cheaper)
                fft = std::make_unique<SmallFft>(N);
                fb.resize((size_t)N);
                ph.resize((size_t)(kSps * P->block));
                for (size_t n = 0; n < ph.size(); n++) { const double t = 2 * kPi * a * (double)n / N; ph[n] = cf((float)std::cos(t), (float)std::sin(t)); }
                allT.resize((size_t)nF);
            }
        }
#if defined(__ARM_NEON)
        if (!fft && nF == 5 && (kSps * P->block) % 4 == 0) {   // the Fast grid: the template is real, so w[n] e^{-j w n} is all the correlation needs
            wrot.resize((size_t)nF * L * 2);
            for (int i = 0; i < nF; i++) for (int n = 0; n < L; n++) {
                wrot[((size_t)i * L + n) * 2] = w[(size_t)n].real() * rotR[(size_t)i][(size_t)n];
                wrot[((size_t)i * L + n) * 2 + 1] = w[(size_t)n].real() * rotI[(size_t)i][(size_t)n];
            }
            allT.resize((size_t)nF);
        }
#endif
        thr = NB + 8.0 * std::sqrt((double)NB) + 6;
        ur.resize((size_t)L); ui.resize((size_t)L);
        eb.resize((size_t)NB);
    }
    long avail() const { return xBase + (long)x.size(); }
    void prepare(long tau) {
        const int bl = kSps * P->block;
        for (int b = 0; b < NB; b++) {
            double e = 0;
            for (int n = b * bl; n < (b + 1) * bl; n++) {
                const cf r = x[(size_t)(tau + n - xBase)];
                ur[(size_t)n] = r.real() * w[(size_t)n].real() + r.imag() * w[(size_t)n].imag();
                ui[(size_t)n] = r.imag() * w[(size_t)n].real() - r.real() * w[(size_t)n].imag();
                e += std::norm(r);
            }
            eb[(size_t)b] = e;
        }
    }
    // the block length (4 * block) is a multiple of 4: four independent partial sums per block, plain float arithmetic (no NaN-checking complex multiply)
    double scoreRot(const float* rr, const float* ri) const {
        const int bl = kSps * P->block;
        double T = 0;
        for (int b = 0; b < NB; b++) {
            float re[4] = {0, 0, 0, 0}, im[4] = {0, 0, 0, 0};
            const float* a = &ur[(size_t)b * bl]; const float* c = &ui[(size_t)b * bl];
            const float* p = rr + (size_t)b * bl; const float* q = ri + (size_t)b * bl;
            for (int n = 0; n < bl; n += 4)
                for (int k = 0; k < 4; k++) {
                    re[k] += a[n + k] * p[n + k] - c[n + k] * q[n + k];
                    im[k] += a[n + k] * q[n + k] + c[n + k] * p[n + k];
                }
            const float sr = (re[0] + re[1]) + (re[2] + re[3]), si = (im[0] + im[1]) + (im[2] + im[3]);
            if (eb[(size_t)b] > 1e-30) T += ((double)sr * sr + (double)si * si) / eb[(size_t)b];
        }
        return T;
    }
    // T of every rotation of the grid for the data prepared at one position (the FFT of v[n] = u[n] e^{+j 2 pi a n / N} gives bin i = sum u e^{-j 2 pi (i - a) n / N})
    void scoreAll() {
        const int bl = kSps * P->block, N = fft->size();
        std::fill(allT.begin(), allT.end(), 0.0);
        for (int b = 0; b < NB; b++) {
            if (!(eb[(size_t)b] > 1e-30)) continue;
            for (int n = 0; n < bl; n++) {
                const float a = ur[(size_t)(b * bl + n)], c = ui[(size_t)(b * bl + n)];
                fb[(size_t)n] = cf(a * ph[(size_t)n].real() - c * ph[(size_t)n].imag(), a * ph[(size_t)n].imag() + c * ph[(size_t)n].real());
            }
            std::fill(fb.begin() + bl, fb.begin() + N, cf(0, 0));
            fft->forward(fb.data());
            const double inv = 1.0 / eb[(size_t)b];
            for (int i = 0; i < nF; i++) allT[(size_t)i] += ((double)fb[(size_t)i].real() * fb[(size_t)i].real() + (double)fb[(size_t)i].imag() * fb[(size_t)i].imag()) * inv;
        }
    }
#if defined(__ARM_NEON)
    // T of the 5 frequencies of the Fast grid at one position, straight from the stream (no prepare pass): sum_b |sum_n r[n] w[n] e^{-j w n}|^2 / e_b
    void scoreFew(long tau) {
        const int bl = kSps * P->block;
        const float* xf = reinterpret_cast<const float*>(&x[(size_t)(tau - xBase)]);
        double T[5] = {0, 0, 0, 0, 0};
        for (int b = 0; b < NB; b++) {
            const float* xp = xf + (size_t)b * bl * 2;
            float32x4_t ar[5], br[5], ai[5], bi[5], en = vdupq_n_f32(0.f);
            for (int f = 0; f < 5; f++) ar[f] = br[f] = ai[f] = bi[f] = vdupq_n_f32(0.f);
            for (int n = 0; n < bl; n += 4) {
                const float32x4x2_t a = vld2q_f32(xp + 2 * n);
                en = vfmaq_f32(vfmaq_f32(en, a.val[0], a.val[0]), a.val[1], a.val[1]);
                for (int f = 0; f < 5; f++) {
                    const float32x4x2_t c = vld2q_f32(&wrot[((size_t)f * L + (size_t)b * bl + n) * 2]);
                    ar[f] = vfmaq_f32(ar[f], a.val[0], c.val[0]); br[f] = vfmaq_f32(br[f], a.val[1], c.val[1]);
                    ai[f] = vfmaq_f32(ai[f], a.val[0], c.val[1]); bi[f] = vfmaq_f32(bi[f], a.val[1], c.val[0]);
                }
            }
            const double e = (double)vaddvq_f32(en);
            if (!(e > 1e-30)) continue;
            for (int f = 0; f < 5; f++) {
                const double sr = (double)vaddvq_f32(ar[f]) - (double)vaddvq_f32(br[f]), si = (double)vaddvq_f32(ai[f]) + (double)vaddvq_f32(bi[f]);
                T[f] += (sr * sr + si * si) / e;
            }
        }
        for (int f = 0; f < 5; f++) allT[(size_t)f] = T[f];
    }
#endif
    double scoreAt(long tau, double f) {
        prepare(tau);
        std::vector<float> rr((size_t)L), ri((size_t)L);
        const double fs = kSps * P->rs;
        for (int n = 0; n < L; n++) { rr[(size_t)n] = (float)std::cos(2 * kPi * f * n / fs); ri[(size_t)n] = (float)-std::sin(2 * kPi * f * n / fs); }
        return scoreRot(rr.data(), ri.data());
    }
    void trim() {
        long keep = nextPos - 8;
        if (cand.valid) keep = std::min(keep, cand.tau - 8);
        if (keep - xBase > 2048) { x.erase(x.begin(), x.begin() + (keep - xBase)); xBase = keep; }
    }
    void skipTo(long inIndex) {
        dec.reset(inIndex);
        x.clear();
        xBase = dec.nextJ;
        nextPos = xBase;
        cand = Cand();
    }
    // finds a preamble in the data so far; true with the burst start (fractional x index) and carrier offset
    bool detect(double& tauOut, double& fOut) {
        for (;;) {
            if (cand.valid && nextPos > cand.tau + L + 12) break;
            if (nextPos + L + 3 > avail()) { trim(); return false; }
            const long tau = nextPos;
            double best = 0; int bi = 0;
#if defined(__ARM_NEON)
            if (!wrot.empty()) { scoreFew(tau); for (int i = 0; i < nF; i++) if (allT[(size_t)i] > best) { best = allT[(size_t)i]; bi = i; } }
            else {
#endif
            prepare(tau);
            if (fft) { scoreAll(); for (int i = 0; i < nF; i++) if (allT[(size_t)i] > best) { best = allT[(size_t)i]; bi = i; } }
            else for (int i = 0; i < nF; i++) { const double T = scoreRot(rotR[(size_t)i].data(), rotI[(size_t)i].data()); if (T > best) { best = T; bi = i; } }
#if defined(__ARM_NEON)
            }
#endif
            if (best > thr && (!cand.valid || best > cand.T)) { cand.valid = true; cand.tau = tau; cand.fi = bi; cand.T = best; }
            nextPos += 2;
        }
        // refine: timing to a fraction of a sample, then the carrier
        double f = fHz[(size_t)cand.fi];
        long c = cand.tau;
        double T[5];
        for (int i = 0; i < 5; i++) T[i] = scoreAt(c + i - 2, f);
        int mi = (int)(std::max_element(T, T + 5) - T);
        mi = std::clamp(mi, 1, 3);
        const double den = T[mi - 1] - 2 * T[mi] + T[mi + 1];
        double dt = den < 0 ? 0.5 * (T[mi - 1] - T[mi + 1]) / den : 0;
        dt = std::clamp(dt, -0.5, 0.5);
        c = c + mi - 2;
        double F[9], bf = -1; int bk = 4;
        for (int i = 0; i < 9; i++) { F[i] = scoreAt(c, f + (i - 4) * fStep / 4); if (F[i] > bf) { bf = F[i]; bk = i; } }
        double df = (bk - 4) * fStep / 4;
        if (bk > 0 && bk < 8) { const double d2 = F[bk - 1] - 2 * F[bk] + F[bk + 1]; if (d2 < 0) df += 0.5 * (F[bk - 1] - F[bk + 1]) / d2 * fStep / 4; }
        tauOut = (double)c + dt;
        fOut = f + df;
        cand = Cand();
        return true;
    }
};

struct Burst {
    bool on = false;
    double tau = 0, f0 = 0, fres = 0, tOff = 0;
    int frame = 0, cls = 0;
    long symOff = 0;               // symbols of the frames already decoded
    std::vector<uint8_t> data;
    std::vector<cf> xm;           // x mixed down by f0, parallel to x
    double sumEs = 0, sumN0 = 0;
    int nObs = 0;
};

}  // namespace

struct Receiver::Impl {
    std::unique_ptr<Prx> prx[kProfiles];
    Burst b;
    int active = -1;
    long total = 0;
    std::vector<RxMessage> out;
    std::vector<cf> tmp;

    explicit Impl(unsigned mask) { for (int i = 0; i < kProfiles; i++) if (mask & (1u << i)) prx[i] = std::make_unique<Prx>((Profile)i); }

    cf evalSym(Prx& r, double t) {
        const long m0 = (long)std::floor(t) - 15, m1 = (long)std::floor(t) + 16;
        float re = 0, im = 0;
        for (long m = m0; m <= m1; m++) {
            const float h = (float)rrc((m - t) / kSps, r.P->alpha);
            const cf v = b.xm[(size_t)(m - r.xBase)];
            re += h * v.real(); im += h * v.imag();
        }
        return cf(re, im) * (1.f / kSps);
    }
    void mixTo(Prx& r, long end) {
        const double fs = kSps * r.P->rs;
        for (long m = r.xBase + (long)b.xm.size(); m < end; m++) {
            const double ph = -2 * kPi * std::fmod(b.f0 * (double)m / fs, 1.0);
            b.xm.push_back(r.x[(size_t)(m - r.xBase)] * cf((float)std::cos(ph), (float)std::sin(ph)));
        }
    }
    void release(long endIn48) {
        b = Burst();
        active = -1;
        for (int i = 0; i < kProfiles; i++) {
            if (!prx[i]) continue;
            Prx& r = *prx[i];
            // a profile that took no part skips to the end; the one that did carries on after the burst
            r.skipTo(std::max(endIn48, (long)0));
        }
    }
    // Training-block receiver for one frame (y: symbol-rate samples, carrier offset taken out up to fres). Least-squares channel taps from each
    // block, interpolated between blocks, an MMSE equaliser per chunk of data symbols, LLRs of the data bits (txl, in transmit order).
    // The first half of each block against the second gives the carrier slope (updates fres).
    void equalise(Prx& r, const Layout& lay, std::vector<cf>& y, double& fres, std::vector<float>& txl, double& sig, double& sigma2) {
        const Params& q = *r.P;
        const int T = q.train, pre = q.pre, post = q.post, Lc = pre + post + 1, rows = T - pre - post, nB = (int)lay.blockStart.size();
        const std::vector<float>& a = trainSeq(r.pr);
        // carrier slope from the halves of the blocks
        cf S(0, 0);
        for (int bi = 0; bi < nB; bi++) {
            cf g1(0, 0), g2(0, 0);
            for (int k = 0; k < T; k++) (k < T / 2 ? g1 : g2) += y[(size_t)(lay.blockStart[(size_t)bi] + k)] * a[(size_t)k];
            S += g2 * std::conj(g1);
        }
        const double dEst = std::clamp(std::arg(S) / (2 * kPi * (T / 2) / q.rs), -r.fStep, r.fStep) * 0.7;
        for (size_t k = 0; k < y.size(); k++) { const double ph = -2 * kPi * dEst * (double)k / q.rs; y[k] *= cf((float)std::cos(ph), (float)std::sin(ph)); }
        fres += dEst;
        // least-squares matrix (fixed per profile): taps = Pinv * observations
        static std::map<int, std::vector<std::complex<double>>> pinvCache;
        std::vector<std::complex<double>>* pinv;
        {
            std::lock_guard<std::mutex> lk(gMu);
            auto& sl = pinvCache[(int)r.pr];
            if (sl.empty()) {
                std::vector<std::vector<double>> G((size_t)Lc, std::vector<double>((size_t)(2 * Lc), 0.0));
                for (int i = 0; i < Lc; i++) for (int j = 0; j < Lc; j++) { double v = 0; for (int k = post; k <= T - 1 - pre; k++) v += (double)a[(size_t)(k - (i - pre))] * a[(size_t)(k - (j - pre))]; G[(size_t)i][(size_t)j] = v; }
                for (int i = 0; i < Lc; i++) G[(size_t)i][(size_t)(Lc + i)] = 1;
                for (int cc = 0; cc < Lc; cc++) {
                    int pv = cc;
                    for (int rr = cc; rr < Lc; rr++) if (std::fabs(G[(size_t)rr][(size_t)cc]) > std::fabs(G[(size_t)pv][(size_t)cc])) pv = rr;
                    std::swap(G[(size_t)cc], G[(size_t)pv]);
                    const double dv = G[(size_t)cc][(size_t)cc];
                    for (auto& v : G[(size_t)cc]) v /= dv;
                    for (int rr = 0; rr < Lc; rr++) if (rr != cc) { const double f = G[(size_t)rr][(size_t)cc]; for (int j = 0; j < 2 * Lc; j++) G[(size_t)rr][(size_t)j] -= f * G[(size_t)cc][(size_t)j]; }
                }
                sl.assign((size_t)(Lc * rows), 0.0);
                for (int i = 0; i < Lc; i++) for (int k = 0; k < rows; k++) {
                    double v = 0;
                    for (int j = 0; j < Lc; j++) v += G[(size_t)i][(size_t)(Lc + j)] * a[(size_t)(post + k - (j - pre))];
                    sl[(size_t)(i * rows + k)] = v;
                }
            }
            pinv = &sl;
        }
        std::vector<std::vector<cf>> ht((size_t)nB, std::vector<cf>((size_t)Lc));
        double nres = 0, ptap = 0;
        int nKept = 0;
        auto estimate = [&]() {
        nres = 0; nKept = 0;
        for (int bi = 0; bi < nB; bi++) {
            const cf* yb = &y[(size_t)lay.blockStart[(size_t)bi]];
            for (int i = 0; i < Lc; i++) {
                std::complex<double> v = 0;
                for (int k = 0; k < rows; k++) v += (*pinv)[(size_t)(i * rows + k)] * std::complex<double>(yb[post + k].real(), yb[post + k].imag());
                ht[(size_t)bi][(size_t)i] = cf((float)v.real(), (float)v.imag());
            }
            double e = 0;
            for (int k = post; k <= T - 1 - pre; k++) {
                cf m(0, 0);
                for (int i = 0; i < Lc; i++) m += ht[(size_t)bi][(size_t)i] * a[(size_t)(k - (i - pre))];
                e += std::norm(yb[k] - m);
            }
            nres += e / std::max(rows - Lc, 1);
        }
        // taps that stay below the estimation noise in every block are noise: drop them (it matters when the channel has one path)
        {
            const double tapVar = 0.75 * std::max(nres / nB, 1e-9) / Lc;
            for (int i = 0; i < Lc; i++) {
                double m = 0;
                for (int bi = 0; bi < nB; bi++) m += std::norm(ht[(size_t)bi][(size_t)i]);
                if (m / nB < 2.5 * tapVar) for (int bi = 0; bi < nB; bi++) ht[(size_t)bi][(size_t)i] = cf(0, 0);
                else nKept++;
            }
        }
        };
        estimate();
        // carrier slope inside the blocks against the fitted model (the echoes make the plain halves wrong by a few Hz)
        for (int pass = 0; pass < 2 && nKept >= 2; pass++) {   // (one path: the halves above are right already)
            cf S3(0, 0);
            for (int bi = 0; bi < nB; bi++) {
                const cf* yb = &y[(size_t)lay.blockStart[(size_t)bi]];
                cf u1(0, 0), u2(0, 0);
                for (int k = post; k <= T - 1 - pre; k++) {
                    cf m(0, 0);
                    for (int i = 0; i < Lc; i++) m += ht[(size_t)bi][(size_t)i] * a[(size_t)(k - (i - pre))];
                    (k < (post + T - pre) / 2 ? u1 : u2) += yb[k] * std::conj(m);
                }
                S3 += u2 * std::conj(u1);
            }
            const double d3 = std::clamp(std::arg(S3) / (2 * kPi * (rows / 2) / q.rs), -20.0, 20.0) * 0.5;
            for (size_t k = 0; k < y.size(); k++) { const double ph = -2 * kPi * d3 * (double)k / q.rs; y[k] *= cf((float)std::cos(ph), (float)std::sin(ph)); }
            fres += d3;
            estimate();
        }
        // finer carrier: the phase of the taps from block to block (the halves leave a few Hz, which is a turn or more between blocks)
        if (nB >= 2) {
            cf S2(0, 0);
            for (int bi = 0; bi + 1 < nB; bi++) {
                if (lay.blockStart[(size_t)bi + 1] - lay.blockStart[(size_t)bi] != T + q.run) continue;
                for (int i = 0; i < Lc; i++) S2 += ht[(size_t)bi + 1][(size_t)i] * std::conj(ht[(size_t)bi][(size_t)i]);
            }
            const double d2 = std::arg(S2) / (2 * kPi * (T + q.run) / q.rs);
            for (size_t k = 0; k < y.size(); k++) { const double ph = -2 * kPi * d2 * (double)k / q.rs; y[k] *= cf((float)std::cos(ph), (float)std::sin(ph)); }
            fres += d2;
            estimate();
        }
        sigma2 = std::max(nres / nB, 1e-9);
        ptap = 0;
        for (int bi = 0; bi < nB; bi++) for (int i = 0; i < Lc; i++) ptap += std::norm(ht[(size_t)bi][(size_t)i]);
        sig = ptap / nB;
        // equaliser per chunk of data symbols (a run is cut into chunks of T)
        const int Mb = q.mb, Nw = 2 * Mb + 1, N = (int)y.size();
        const size_t nd = lay.dataAt.size();
        size_t i = 0;
        std::vector<cf> hh((size_t)Lc), R((size_t)Nw * Nw), g((size_t)Nw), wv((size_t)Nw);
        while (i < nd) {
            size_t j = i + 1;
            const int k0 = lay.dataAt[i];
            while (j < nd && j - i < (size_t)T && lay.dataAt[j] == lay.dataAt[j - 1] + 1) j++;
            const double kc = 0.5 * (k0 + lay.dataAt[j - 1]);
            int bi = 0;
            while (bi + 2 < nB && lay.blockStart[(size_t)bi + 1] <= k0) bi++;
            const double c0 = lay.blockStart[(size_t)bi] + 0.5 * (T - 1), c1 = lay.blockStart[(size_t)std::min(bi + 1, nB - 1)] + 0.5 * (T - 1);
            const float u = c1 > c0 ? (float)std::clamp((kc - c0) / (c1 - c0), 0.0, 1.0) : 0.f;
            for (int t = 0; t < Lc; t++) hh[(size_t)t] = ht[(size_t)bi][(size_t)t] * (1 - u) + ht[(size_t)std::min(bi + 1, nB - 1)][(size_t)t] * u;
            // R[m1][m2] = sum_d h_d conj(h_(d - (m1 - m2))) + sigma2 delta;  g_m = h_m
            for (int m1 = 0; m1 < Nw; m1++) for (int m2 = 0; m2 < Nw; m2++) {
                const int dl = m1 - m2;
                cf v(0, 0);
                for (int dd = 0; dd < Lc; dd++) { const int e = dd - dl; if (e >= 0 && e < Lc) v += hh[(size_t)dd] * std::conj(hh[(size_t)e]); }
                if (dl == 0) v += (float)sigma2;
                R[(size_t)(m1 * Nw + m2)] = v;
            }
            for (int m = 0; m < Nw; m++) { const int dm = (m - Mb) + pre; g[(size_t)m] = (dm >= 0 && dm < Lc) ? hh[(size_t)dm] : cf(0, 0); }
            // Cholesky R = L L^H, solve R w = g
            std::vector<cf> Lm = R;
            bool ok = true;
            for (int c1i = 0; c1i < Nw && ok; c1i++) {
                for (int r1 = c1i; r1 < Nw; r1++) {
                    cf v = Lm[(size_t)(r1 * Nw + c1i)];
                    for (int k = 0; k < c1i; k++) v -= Lm[(size_t)(r1 * Nw + k)] * std::conj(Lm[(size_t)(c1i * Nw + k)]);
                    if (r1 == c1i) { if (v.real() <= 1e-12f) { ok = false; break; } Lm[(size_t)(r1 * Nw + c1i)] = cf(std::sqrt(v.real()), 0); }
                    else Lm[(size_t)(r1 * Nw + c1i)] = v / Lm[(size_t)(c1i * Nw + c1i)].real();
                }
            }
            double mu = 0;
            if (ok) {
                std::vector<cf> z((size_t)Nw);
                for (int m = 0; m < Nw; m++) { cf v = g[(size_t)m]; for (int k = 0; k < m; k++) v -= Lm[(size_t)(m * Nw + k)] * z[(size_t)k]; z[(size_t)m] = v / Lm[(size_t)(m * Nw + m)].real(); }
                for (int m = Nw - 1; m >= 0; m--) { cf v = z[(size_t)m]; for (int k = m + 1; k < Nw; k++) v -= std::conj(Lm[(size_t)(k * Nw + m)]) * wv[(size_t)k]; wv[(size_t)m] = v / Lm[(size_t)(m * Nw + m)].real(); }
                cf mc(0, 0);
                for (int m = 0; m < Nw; m++) mc += std::conj(wv[(size_t)m]) * g[(size_t)m];
                mu = mc.real();
            }
            mu = std::clamp(mu, 1e-3, 0.999);
            const double vn = (1.0 - mu) / mu;   // noise + residual echo on the normalised output, per complex symbol
            for (size_t t = i; t < j; t++) {
                const int k = lay.dataAt[t];
                cf zz(0, 0);
                if (ok) for (int m = 0; m < Nw; m++) { const int kk = k + m - Mb; if (kk >= 0 && kk < N) zz += std::conj(wv[(size_t)m]) * y[(size_t)kk]; }
                zz /= (float)mu;
                if (q.bps == 1) txl[t] = (float)(4.0 * zz.real() / vn);
                else { txl[2 * t] = (float)(2.8284271 * zz.real() / vn); txl[2 * t + 1] = (float)(2.8284271 * zz.imag() / vn); }
            }
            i = j;
        }
    }
    // decodes frames as far as the data goes; true when the burst is over
    bool run(Prx& r) {
        const Params& q = *r.P;
        const std::vector<int>& cl = classes(r.pr);
        for (;;) {
            const int Z = b.frame == 0 ? cl[(size_t)b.cls] : fullZ(r.pr);
            const bool shortCls = isShortClass(r.pr, Z);
            const Layout& lay = layout(r.pr, Z);
            const kaalm::LdpcLong& code = ldpc(r.pr, Z);
            const int N = lay.N;
            const double t0 = b.tau + kSps * (double)(q.preamble + b.symOff);
            const long need = (long)std::floor(t0 + kSps * (N + 2.0)) + 20;
            if (need >= r.avail()) return false;
            mixTo(r, need + 1);
            const double rs = q.rs;
            double tOff = b.tOff, fres = b.fres;
            auto frameY = [&](double toff, std::vector<cf>& y) {
                y.resize((size_t)N);
                for (int k = 0; k < N; k++) y[(size_t)k] = evalSym(r, t0 + kSps * (k + toff));
            };
            std::vector<cf> y;
            const int nP = (int)lay.pilotAt.size();
            auto pilotObs = [&](const std::vector<cf>& yy, std::vector<cf>& h) {
                h.resize((size_t)nP);
                for (int j = 0; j < nP; j++) h[(size_t)j] = yy[(size_t)lay.pilotAt[(size_t)j]] * pilotSign(j);
            };
            std::vector<cf> h;
            std::vector<float> txl((size_t)code.n());
            double sig = 0, sigma2 = 1e-9;
            frameY(tOff, y);
            // carrier slope from the pilots (the preamble search leaves a fraction of a step)
            auto rotate = [&](double hz) {
                for (int k = 0; k < N; k++) { const double ph = -2 * kPi * hz * k / rs; y[(size_t)k] *= cf((float)std::cos(ph), (float)std::sin(ph)); }
            };
            rotate(fres);
            if (q.train > 1) {
                equalise(r, lay, y, fres, txl, sig, sigma2);
            } else {
            pilotObs(y, h);
            cf S(0, 0);
            for (int j = 0; j + 2 < nP; j++) S += h[(size_t)j + 1] * std::conj(h[(size_t)j]);
            const double dEst = std::clamp(std::arg(S) / (2 * kPi * q.pilotEvery / rs), -r.fStep, r.fStep) * 0.5;
            rotate(dEst);
            fres += dEst;
            pilotObs(y, h);
            // smoothed channel at the pilots, then linear in between
            std::vector<cf> hs((size_t)nP);
            for (int j = 0; j < nP; j++) {
                cf a(0, 0); float ws = 0;
                for (int m = -q.smoothW; m <= q.smoothW; m++) {
                    const int jj = j + m;
                    if (jj < 0 || jj >= nP) continue;
                    const float wt = (float)(q.smoothW + 1 - std::abs(m));
                    a += wt * h[(size_t)jj]; ws += wt;
                }
                hs[(size_t)j] = a / ws;
            }
            double nv = 0; int cnt = 0;
            for (int j = 0; j + 1 < nP; j++) { nv += std::norm(h[(size_t)j + 1] - h[(size_t)j]); cnt++; }
            for (int j = 0; j < nP; j++) sig += std::norm(hs[(size_t)j]);
            sig /= nP;
            sigma2 = std::max(nv / (2.0 * std::max(cnt, 1)), 1e-9);
            int pj = 0;
            for (size_t i = 0; i < lay.dataAt.size(); i++) {
                const int k = lay.dataAt[i];
                while (pj + 1 < nP && lay.pilotAt[(size_t)pj + 1] < k) pj++;
                const int k0 = lay.pilotAt[(size_t)pj], k1 = lay.pilotAt[(size_t)std::min(pj + 1, nP - 1)];
                const float u = k1 > k0 ? (float)(k - k0) / (float)(k1 - k0) : 0.f;
                const cf hk = hs[(size_t)pj] * (1 - u) + hs[(size_t)std::min(pj + 1, nP - 1)] * u;
                const cf c = y[(size_t)k] * std::conj(hk);
                if (q.bps == 1) txl[i] = (float)(4.0 * c.real() / sigma2);
                else { txl[2 * i] = (float)(2.8284271 * c.real() / sigma2); txl[2 * i + 1] = (float)(2.8284271 * c.imag() / sigma2); }
            }
            }
            std::vector<float> llr((size_t)code.n());
            const std::vector<int>& perm = interleaver(r.pr, Z);
            for (int i = 0; i < code.n(); i++) llr[(size_t)perm[(size_t)i]] = txl[(size_t)i];
            std::vector<uint8_t> hard((size_t)code.n());
            code.decodeFast(llr.data(), nullptr, hard.data(), 60);
            const int ib = frameInfoBytes(r.pr, Z);
            std::vector<uint8_t> info((size_t)ib, 0);
            for (int i = 0; i < code.k(); i++) info[(size_t)i / 8] |= (uint8_t)((hard[(size_t)i] ^ whiten(i)) << (7 - i % 8));
            const uint16_t c = crc16(info.data(), (size_t)ib - 2);
            const bool good = c == (uint16_t)((info[(size_t)ib - 2] << 8) | info[(size_t)ib - 1]) && (shortCls || (info[0] & 0x7F) == b.frame);
            if (!good) {
                if (b.frame == 0 && (size_t)b.cls + 1 < cl.size()) { b.cls++; continue; }   // not this class: the next longer one
                return true;   // a lost frame loses the message
            }
            b.tOff = tOff; b.fres = fres;
            b.sumEs += sig; b.sumN0 += sigma2; b.nObs++;
            b.symOff += N;
            auto emit = [&]() {
                RxMessage m;
                m.profile = r.pr; m.data = b.data; m.frames = b.frame;
                const double es = b.sumEs / std::max(b.sumN0, 1e-12);
                m.esn0Db = (float)(10 * std::log10(std::max(es, 1e-9)));
                m.snrDb = (float)(10 * std::log10(std::max(es * q.rs / 2500.0, 1e-9)));
                m.offsetHz = b.f0 + b.fres;
                m.startSec = (b.tau * r.D) / kFsAir;
                out.push_back(std::move(m));
            };
            if (shortCls) {
                b.data.assign(info.begin(), info.begin() + ib - 2);
                while (!b.data.empty() && b.data.back() == 0) b.data.pop_back();
                b.frame = 1;
                emit();
                return true;
            }
            b.data.insert(b.data.end(), info.begin() + 1, info.begin() + ib - 2);
            b.frame++;
            if (info[0] & 0x80) {
                while (!b.data.empty() && b.data.back() == 0) b.data.pop_back();
                if (!b.data.empty() && b.data.back() == 0x80) {
                    b.data.pop_back();
                    emit();
                }
                return true;
            }
            if (b.frame >= 128) return true;
        }
    }
};

Receiver::Receiver(unsigned speedMask) : p_(new Impl(speedMask & 7u)) {}
Receiver::~Receiver() = default;
int Receiver::busyProfile() const { return p_->active; }
std::vector<RxMessage> Receiver::take() { std::vector<RxMessage> o; o.swap(p_->out); return o; }

void Receiver::push(const cf* in, size_t n) {
    Impl& m = *p_;
    const long end = m.total + (long)n;
    for (int i = 0; i < kProfiles; i++) {
        if (!m.prx[i]) continue;
        Prx& r = *m.prx[i];
        r.dec.process(in, n, r.x);
        if (m.active >= 0 && m.active != i && r.x.size() > 400000) r.skipTo(end);   // a long burst of another profile: do not buffer for ever
    }
    m.total = end;
    for (int guard = 0; guard < 8; guard++) {
        if (m.active < 0) {
            for (int i = 0; i < kProfiles && m.active < 0; i++) {
                if (!m.prx[i]) continue;
                Prx& r = *m.prx[i];
                double tau, f;
                if (!r.detect(tau, f)) continue;
                m.active = i;
                m.b = Burst();
                m.b.on = true; m.b.tau = tau; m.b.f0 = f;
            }
            if (m.active < 0) return;
        }
        Prx& r = *m.prx[m.active];
        if (!m.run(r)) return;
        // burst over: everybody resumes after the burst (its last frame's end), the active one keeps the samples it has
        const double endX = m.b.tau + kSps * (double)(r.P->preamble + (m.b.frame > 0 ? m.b.symOff : (long)layout(r.pr, classes(r.pr)[(size_t)m.b.cls]).N));
        const int a = m.active;
        const bool gave = m.b.frame > 0;
        m.b = Burst();
        m.active = -1;
        r.nextPos = std::max(r.nextPos, (long)std::ceil(endX));
        r.cand = Prx::Cand();
        // a burst that gave frames is over for the others too; a false alarm (nothing decoded) leaves their search where it was
        if (gave) for (int j = 0; j < kProfiles; j++) if (j != a && m.prx[j]) m.prx[j]->skipTo(end);
    }
}

}  // namespace dect2::narrow
