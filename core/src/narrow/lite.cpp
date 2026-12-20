// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KA-NARROW Lite profile (KAAL-Lite). See lite.h for the design.
#include "dect2/narrow/lite.h"
#include "dect2/kaalm/ldpc_long.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <deque>

namespace dect2::narrow::lite {
namespace {

constexpr int N = 120, CP = 15, SYM = 135, NC = 48, NP = 12, ND = 36, SS = 32, DEC = 8;
constexpr int BLK = 2 * SS;                                        // symbols of one block (two superframes), the span of the interleaver
constexpr int NBITS = 2 * ND * BLK;                                // coded bits of a block: 4608
constexpr int INFO_BITS = kInfoBytes * 8;                          // 1824
constexpr int FAR_KB = 10, FAR_Z = 192, CLEAR_KB = 19, CLEAR_Z = 96;   // Far: n 4608, k 1920 (shortened to 1824); Clear: n 2304, k 1824, two words
constexpr int RESYNC_BLOCKS = 2;                                   // a preamble + training symbol before every 2nd block
constexpr int PERIOD = 30, PREREP = 14, PRE = PERIOD * PREREP;     // preamble: 420 samples at 6 kHz
constexpr int W0 = 12;                                              // the DFT window starts this far into the cyclic prefix
constexpr int NT = 12, TAU0 = -12, TAUSTEP = 2;                      // channel taps at -8, -6 .. +6 samples
constexpr int NTAPS_FIR = 129;
constexpr double PI = 3.14159265358979323846;
constexpr float kPilotAmp = 1.0f;
constexpr int kBadLimit = 4;


struct Rng {
    uint32_t s;
    explicit Rng(uint32_t seed) : s(seed ? seed : 1u) {}
    uint32_t next() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
};

using cd = std::complex<double>;

struct Tables {
    std::vector<cf> pre;               // one period of the preamble, unit power
    std::vector<cf> train;             // the training symbol with prefix, SYM samples
    std::vector<float> trainX;         // its carriers (BPSK)
    std::vector<int> perm;             // interleaver of the superframe's coded bits
    std::vector<uint8_t> white;        // whitening of the info bits
    uint8_t pilotSign[BLK][NP];
    std::vector<cf> tw;                // e^{-j 2 pi k n / N}, [carrier kk][n]
    std::vector<float> fir;            // the 6 kHz <-> 48 kHz low-pass
    cf W[NT][NP];                      // LS channel taps from the pilots
    cf B[NC][NT];                      // taps to carriers
    std::shared_ptr<const kaalm::LdpcLong> codeC, codeF;
    float symAmp;
};

inline int pilotCarrier(int j) { return 4 * j; }
inline double kOf(int kk) { return kk - 24; }

void symbolTime(const Tables& T, const float* X /*NC real values*/, const cf* Xc, std::vector<cf>& out) {
    // out: SYM samples (prefix + N); X (real, BPSK) or Xc (complex) holds the NC carriers
    std::vector<cf> z((size_t)N);
    for (int n = 0; n < N; n++) {
        cd a = 0;
        for (int kk = 0; kk < NC; kk++) {
            const cf x = Xc ? Xc[kk] : cf(X[kk], 0);
            if (x == cf(0, 0)) continue;
            const double ph = 2 * PI * kOf(kk) * n / N;
            a += cd(x.real(), x.imag()) * cd(std::cos(ph), std::sin(ph));
        }
        z[(size_t)n] = cf((float)a.real() * T.symAmp, (float)a.imag() * T.symAmp);
    }
    out.resize((size_t)SYM);
    for (int i = 0; i < CP; i++) out[(size_t)i] = z[(size_t)(N - CP + i)];
    for (int i = 0; i < N; i++) out[(size_t)(CP + i)] = z[(size_t)i];
}

const Tables& tables() {
    static const Tables T = [] {
        Tables t;
        t.symAmp = 1.0f / std::sqrt((float)ND + (float)NP * kPilotAmp * kPilotAmp);
        // preamble period: 12 lines 200 Hz apart, quadratic phases, unit power
        t.pre.assign((size_t)PERIOD, cf(0, 0));
        double pw = 0;
        for (int n = 0; n < PERIOD; n++) {
            cd a = 0;
            for (int j = -6; j < 6; j++) { const double ph = PI * j * j / 12.0 + 2 * PI * j * n / PERIOD; a += cd(std::cos(ph), std::sin(ph)); }
            t.pre[(size_t)n] = cf((float)a.real(), (float)a.imag());
            pw += std::norm(a);
        }
        const float g = (float)(1.0 / std::sqrt(pw / PERIOD));
        for (auto& v : t.pre) v *= g;
        // training symbol
        Rng r(0x7a11u);
        t.trainX.resize((size_t)NC);
        for (int i = 0; i < NC; i++) t.trainX[(size_t)i] = (r.next() >> 7) & 1 ? 1.f : -1.f;
        {
            // all 48 carriers at unit amplitude: scale to unit power
            std::vector<cf> z;
            Tables tmp; tmp.symAmp = 1.0f / std::sqrt((float)NC);
            symbolTime(tmp, t.trainX.data(), nullptr, z);
            t.train = z;
        }
        // interleaver and whitening
        const int nCoded = NBITS;
        t.perm.resize((size_t)nCoded);
        for (int i = 0; i < nCoded; i++) t.perm[(size_t)i] = i;
        Rng rp(0xc0debeefu);
        for (int i = nCoded - 1; i > 0; i--) std::swap(t.perm[(size_t)i], t.perm[rp.next() % (uint32_t)(i + 1)]);
        t.white.resize((size_t)INFO_BITS);
        Rng rw(0x5eed1234u);
        for (auto& b : t.white) b = (uint8_t)((rw.next() >> 9) & 1);
        Rng rs(0xa5a5u);
        for (int s = 0; s < BLK; s++) for (int j = 0; j < NP; j++) t.pilotSign[s][j] = (uint8_t)((rs.next() >> 11) & 1);
        t.tw.resize((size_t)NC * N);
        for (int kk = 0; kk < NC; kk++) for (int n = 0; n < N; n++) { const double ph = -2 * PI * kOf(kk) * n / N; t.tw[(size_t)kk * N + n] = cf((float)std::cos(ph), (float)std::sin(ph)); }
        // FIR
        t.fir.resize((size_t)NTAPS_FIR);
        const double fc = 2900.0 / 48000.0; double sum = 0;
        for (int j = 0; j < NTAPS_FIR; j++) {
            const double x = j - (NTAPS_FIR - 1) / 2.0;
            const double s = x == 0 ? 2 * fc : std::sin(2 * PI * fc * x) / (PI * x);
            const double w = 0.42 - 0.5 * std::cos(2 * PI * j / (NTAPS_FIR - 1)) + 0.08 * std::cos(4 * PI * j / (NTAPS_FIR - 1));
            t.fir[(size_t)j] = (float)(s * w); sum += s * w;
        }
        for (auto& v : t.fir) v = (float)(v / sum);
        // channel model matrices
        cd A[NP][NT];
        for (int j = 0; j < NP; j++) for (int m = 0; m < NT; m++) { const double ph = -2 * PI * kOf(pilotCarrier(j)) * (TAU0 + TAUSTEP * m) / N; A[j][m] = cd(std::cos(ph), std::sin(ph)); }
        cd G[NT][2 * NT];
        const double lambda = 0.15;
        for (int a = 0; a < NT; a++) for (int b = 0; b < NT; b++) {
            cd s = 0; for (int j = 0; j < NP; j++) s += std::conj(A[j][a]) * A[j][b];
            G[a][b] = s + (a == b ? lambda : 0.0); G[a][NT + b] = a == b ? 1.0 : 0.0;
        }
        for (int c = 0; c < NT; c++) {   // Gauss-Jordan
            int pv = c; for (int r2 = c + 1; r2 < NT; r2++) if (std::abs(G[r2][c]) > std::abs(G[pv][c])) pv = r2;
            for (int k = 0; k < 2 * NT; k++) std::swap(G[c][k], G[pv][k]);
            const cd d = G[c][c];
            for (int k = 0; k < 2 * NT; k++) G[c][k] /= d;
            for (int r2 = 0; r2 < NT; r2++) if (r2 != c) { const cd f = G[r2][c]; for (int k = 0; k < 2 * NT; k++) G[r2][k] -= f * G[c][k]; }
        }
        for (int m = 0; m < NT; m++) for (int j = 0; j < NP; j++) {
            cd s = 0; for (int a = 0; a < NT; a++) s += G[m][NT + a] * std::conj(A[j][a]);
            t.W[m][j] = cf((float)s.real(), (float)s.imag());
        }
        for (int kk = 0; kk < NC; kk++) for (int m = 0; m < NT; m++) { const double ph = -2 * PI * kOf(kk) * (TAU0 + TAUSTEP * m) / N; t.B[kk][m] = cf((float)std::cos(ph), (float)std::sin(ph)); }
        t.codeC = std::make_shared<kaalm::LdpcLong>(CLEAR_KB, CLEAR_Z, 1u);
        t.codeF = std::make_shared<kaalm::LdpcLong>(FAR_KB, FAR_Z, 1u);
        return t;
    }();
    return T;
}

inline cf cis(double ph) { return cf((float)std::cos(ph), (float)std::sin(ph)); }

}  // namespace

// ---------------------------------------------------------------- packing
std::vector<uint8_t> packSuper(const Super& s) {
    std::vector<uint8_t> b((size_t)kInfoBytes, 0);
    b[0] = (uint8_t)((s.end ? 1 : 0) | (s.voice ? 2 : 0) | ((s.msgId & 63) << 2));
    b[1] = s.seq; b[2] = s.sideIdx;
    for (int i = 0; i < kSideBytes; i++) b[(size_t)(3 + i)] = s.side[i];
    for (size_t i = 0; i < s.area.size() && i < (size_t)kAreaBytes; i++) b[(size_t)(10 + i)] = s.area[i];
    const uint16_t c = crc16(b.data(), (size_t)(kInfoBytes - 2));
    b[kInfoBytes - 2] = (uint8_t)(c >> 8); b[kInfoBytes - 1] = (uint8_t)c;
    return b;
}
bool unpackSuper(const std::vector<uint8_t>& b, Super& s) {
    if (b.size() != (size_t)kInfoBytes) return false;
    const uint16_t c = crc16(b.data(), (size_t)(kInfoBytes - 2));
    if (b[kInfoBytes - 2] != (uint8_t)(c >> 8) || b[kInfoBytes - 1] != (uint8_t)c) return false;
    s.end = b[0] & 1; s.voice = (b[0] >> 1) & 1; s.msgId = (uint8_t)(b[0] >> 2);
    s.seq = b[1]; s.sideIdx = b[2];
    for (int i = 0; i < kSideBytes; i++) s.side[i] = b[(size_t)(3 + i)];
    s.area.assign(b.begin() + 10, b.begin() + 10 + kAreaBytes);
    return true;
}

// ---------------------------------------------------------------- transmitter
struct Modulator::Impl {
    std::deque<cf> hist;        // the last 17 inputs at 6 kHz, newest first
    uint64_t idx = 0;           // 48 kHz sample counter for the 1500 Hz mixer
    int blocks = 0;             // blocks sent in this over
    Impl() { hist.assign(17, cf(0, 0)); }
    std::vector<cf> up(const std::vector<cf>& x) {
        const Tables& T = tables();
        std::vector<cf> o;
        o.reserve(x.size() * DEC);
        for (cf v : x) {
            hist.pop_back(); hist.push_front(v);
            for (int p = 0; p < DEC; p++) {
                cf a(0, 0);
                for (int i = 0; i < 17; i++) { const int k = DEC * i + p; if (k < NTAPS_FIR) a += hist[(size_t)i] * T.fir[(size_t)k]; }
                a *= (float)DEC;
                o.push_back(a * cis(2 * PI * kCentreHz * (double)(idx % 48000) / 48000.0));
                idx++;
            }
        }
        return o;
    }
};
// preamble + training symbol (6 kHz samples): at the start of an over and again before every `RESYNC_BLOCKS`th block, for a late joiner
static std::vector<cf> syncBurst() {
    const Tables& T = tables();
    std::vector<cf> x;
    for (int r = 0; r < PREREP; r++) x.insert(x.end(), T.pre.begin(), T.pre.end());
    x.insert(x.end(), T.train.begin(), T.train.end());
    return x;
}
Modulator::Modulator() : p_(std::make_unique<Impl>()) { tables(); }
Modulator::~Modulator() = default;

std::vector<cf> Modulator::start() {
    p_->blocks = 0;
    return p_->up(syncBurst());
}

std::vector<cf> Modulator::finish() { return p_->up(std::vector<cf>(17, cf(0, 0))); }

std::vector<cf> Modulator::block(const std::vector<Super>& sv) {
    if (sv.size() != 1 && sv.size() != 2) return {};
    const Tables& T = tables();
    const bool far = sv.size() == 1;
    std::vector<uint8_t> sent((size_t)NBITS);
    auto infoBits = [&](const Super& s, uint8_t* bits) {
        const std::vector<uint8_t> info = packSuper(s);
        for (int i = 0; i < INFO_BITS; i++) bits[i] = (uint8_t)(((info[(size_t)i / 8] >> (7 - i % 8)) & 1) ^ T.white[(size_t)i]);
    };
    if (far) {
        std::vector<uint8_t> bits((size_t)T.codeF->k(), 0), cw((size_t)T.codeF->n());
        infoBits(sv[0], bits.data());
        T.codeF->encode(bits.data(), cw.data());
        // the 96 padding bits (known zeros) are not sent; the first 96 coded bits are sent twice instead
        for (int s = 0; s < NBITS; s++) sent[(size_t)s] = cw[(size_t)(s < INFO_BITS ? s : s < NBITS - (FAR_KB * FAR_Z - INFO_BITS) ? s + (FAR_KB * FAR_Z - INFO_BITS) : s - (NBITS - (FAR_KB * FAR_Z - INFO_BITS)))];
    } else {
        for (int c = 0; c < 2; c++) {
            std::vector<uint8_t> bits((size_t)T.codeC->k()), cw((size_t)T.codeC->n());
            infoBits(sv[(size_t)c], bits.data());
            T.codeC->encode(bits.data(), cw.data());
            std::copy(cw.begin(), cw.end(), sent.begin() + (long)c * T.codeC->n());
        }
    }
    std::vector<uint8_t> tx((size_t)NBITS);
    for (int i = 0; i < NBITS; i++) tx[(size_t)i] = sent[(size_t)T.perm[(size_t)i]];
    std::vector<cf> x, sym;
    if (p_->blocks > 0 && p_->blocks % RESYNC_BLOCKS == 0) x = syncBurst();
    p_->blocks++;
    const float r2 = 0.70710678f;
    for (int t = 0; t < BLK; t++) {
        cf X[NC];
        int d = 0;
        for (int kk = 0; kk < NC; kk++) {
            if (kk % 4 == 0) X[kk] = cf(T.pilotSign[t][kk / 4] ? kPilotAmp : -kPilotAmp, 0);
            else {
                const size_t b = (size_t)(t * ND + d) * 2; d++;
                X[kk] = cf((1.f - 2.f * tx[b]) * r2, (1.f - 2.f * tx[b + 1]) * r2);
            }
        }
        symbolTime(T, nullptr, X, sym);
        x.insert(x.end(), sym.begin(), sym.end());
    }
    return p_->up(x);
}

// ---------------------------------------------------------------- receiver
struct Receiver::Impl {
    // front end
    std::vector<cf> ring = std::vector<cf>((size_t)NTAPS_FIR, cf(0, 0));
    size_t rp = 0; uint64_t n48 = 0;
    // 6 kHz stream
    std::vector<cf> r; long base = 0;     // r[0] is sample index base
    long avail() const { return base + (long)r.size(); }
    cf at(long i) const { return i < base || i >= avail() ? cf(0, 0) : r[(size_t)(i - base)]; }
    // state
    enum St { Search, Fine, Track } st = Search;
    long t0 = 0;                           // search restarts here: samples before it count as silence
    long tpos = 0;                         // next sample the search looks at
    cd P = 0; double E = 0;
    double Mbest = 0; long nBest = 0, tBest = 0; cd Pbest = 0;
    // tracking
    long symStart = 0; double freq = 0; int bad = 0; double tauAvg = 0, tauRef = 0; bool tauInit = false;
    double lastSnr = 0;
    std::vector<std::array<cf, NC>> Y;     // symbols of the superframe being collected
    uint8_t seqLast = 0;
    bool lastFar = true; int blocksSince = 0;
    std::vector<Event> ev;

    void pushSample(cf x) {
        const Tables& T = tables();
        const double ph = -2 * PI * kCentreHz * (double)(n48 % 48000) / 48000.0;
        ring[rp] = x * cis(ph);
        rp = (rp + 1) % ring.size(); n48++;
        if (n48 % DEC == 0) {
            cf a(0, 0);
            for (int j = 0; j < NTAPS_FIR; j++) a += ring[(rp + ring.size() - 1 - (size_t)j) % ring.size()] * T.fir[(size_t)j];
            r.push_back(a);
        }
    }

    void trim(long keepFrom) {
        if (keepFrom > base + 4096) { const long d = std::min<long>(keepFrom - base, (long)r.size()); keepFrom = base + d; r.erase(r.begin(), r.begin() + d); base = keepFrom; }
    }

    // ---- search: Schmidl-Cox at lag 30 over a window of 390 products
    void search() {
        constexpr int L = PRE - PERIOD;
        while (tpos < avail()) {
            const long t = tpos;
            auto rr = [&](long i) { return i < t0 ? cf(0, 0) : at(i); };
            const cf a = rr(t), b = rr(t - PERIOD), c = rr(t - L), d = rr(t - PRE);
            P += cd(a.real(), a.imag()) * std::conj(cd(b.real(), b.imag())) - cd(c.real(), c.imag()) * std::conj(cd(d.real(), d.imag()));
            E += std::norm(a) - std::norm(c);
            tpos++;
            if (E < 1e-9) { P = 0; E = 0; Mbest = 0; continue; }
            const double M = std::norm(P) / (E * E);
            if (M > 0.05 && M > Mbest) { Mbest = M; nBest = t - (PRE - 1); tBest = t; Pbest = P; }
            if (Mbest > 0 && t - tBest > 100) {
                st = Fine;
                return;
            }
        }
        trim(tpos - PRE - 64);
    }

    void restartSearch(long from) {
        st = Search; t0 = from; tpos = from; P = 0; E = 0; Mbest = 0; Y.clear();
    }

    // ---- fine timing from the training symbol, carrier offset from two lags
    void fine() {
        const Tables& T = tables();
        const long need = nBest + PRE + 60 + SYM + 8;
        if (avail() < need) return;
        double f0 = std::atan2(Pbest.imag(), Pbest.real()) / (2 * PI * PERIOD / 6000.0);
        double bestC = -1; long bestS = 0;
        double Et = 0; for (const cf& v : T.train) Et += std::norm(v);
        auto derot = [&](long i, double f) { return at(i) * cis(-2 * PI * f * (double)i / 6000.0); };
        for (long s = nBest + PRE - 50; s <= nBest + PRE + 50; s++) {
            cd c = 0; double er = 0;
            for (int m = 0; m < SYM; m++) { const cf v = derot(s + m, f0); c += cd(v.real(), v.imag()) * std::conj(cd(T.train[(size_t)m].real(), T.train[(size_t)m].imag())); er += std::norm(v); }
            const double C = std::norm(c) / (Et * er + 1e-12);
            if (C > bestC) { bestC = C; bestS = s; }
        }
        if (bestC < 0.08) { restartSearch(tpos); return; }
        // finer carrier offset: lag 120 on the preamble
        const long pre0 = bestS - PRE;
        cd q = 0;
        for (long u = pre0 + 150; u < pre0 + PRE - 8; u++) { const cf a = derot(u, f0), b = derot(u - 120, f0); q += cd(a.real(), a.imag()) * std::conj(cd(b.real(), b.imag())); }
        f0 += std::atan2(q.imag(), q.real()) / (2 * PI * 120 / 6000.0);
        // centre the window on the delay profile of the training symbol (all carriers known): in a two-path channel the correlation peak can sit on the late path
        long shift = 0;
        {
            std::vector<cf> zt((size_t)N);
            cd rot0 = std::polar(1.0, -2 * PI * f0 * (double)(bestS + W0) / 6000.0); const cd st0 = std::polar(1.0, -2 * PI * f0 / 6000.0);
            for (int n = 0; n < N; n++) { const cf v = at(bestS + W0 + n); zt[(size_t)n] = cf((float)(v.real() * rot0.real() - v.imag() * rot0.imag()), (float)(v.real() * rot0.imag() + v.imag() * rot0.real())); rot0 *= st0; }
            std::array<cd, NC> Hk{};
            for (int kk = 0; kk < NC; kk++) { cd a = 0; const cf* w = &T.tw[(size_t)kk * N]; for (int n = 0; n < N; n++) a += cd(zt[(size_t)n].real(), zt[(size_t)n].imag()) * cd(w[n].real(), w[n].imag()); Hk[(size_t)kk] = a * (double)T.trainX[(size_t)kk]; }
            double sw = 0, sc = 0, pmax = 0; std::array<double, 33> pw{};
            for (int tau = -16; tau <= 16; tau++) {
                cd a = 0; for (int kk = 0; kk < NC; kk++) { const double ph = 2 * PI * kOf(kk) * tau / N; a += Hk[(size_t)kk] * cd(std::cos(ph), std::sin(ph)); }
                pw[(size_t)(tau + 16)] = std::norm(a); pmax = std::max(pmax, pw[(size_t)(tau + 16)]);
            }
            for (int tau = -16; tau <= 16; tau++) if (pw[(size_t)(tau + 16)] > 0.15 * pmax) { sw += pw[(size_t)(tau + 16)]; sc += pw[(size_t)(tau + 16)] * tau; }
            if (sw > 0) shift = std::lround(sc / sw - (TAU0 + TAUSTEP * (NT - 1) / 2.0));
            shift = std::clamp<long>(shift, -12, 12);
        }
        bestS += shift;
        freq = f0; symStart = bestS + SYM; bad = 0; blocksSince = 0; tauInit = false; tauAvg = 0; seqLast = 0; Y.clear();
        Event e; e.kind = Event::Start; e.offsetHz = freq; ev.push_back(e);
        st = Track;
    }

    // ---- tracking
    bool symbol() {
        const Tables& T = tables();
        const long ws = symStart + (long)Y.size() * SYM + W0;
        if (avail() < ws + N + 2) return false;
        std::array<cf, NC> y{};
        std::vector<cf> z((size_t)N);
        cd rot = std::polar(1.0, -2 * PI * freq * (double)ws / 6000.0);
        const cd step = std::polar(1.0, -2 * PI * freq / 6000.0);
        for (int n = 0; n < N; n++) { const cf v = at(ws + n); z[(size_t)n] = cf((float)(v.real() * rot.real() - v.imag() * rot.imag()), (float)(v.real() * rot.imag() + v.imag() * rot.real())); rot *= step; }
        for (int kk = 0; kk < NC; kk++) {
            cf a(0, 0); const cf* w = &T.tw[(size_t)kk * N];
            for (int n = 0; n < N; n++) a += z[(size_t)n] * w[n];
            y[(size_t)kk] = a;
        }
        Y.push_back(y);
        return true;
    }

    void decodeBlock() {
        const Tables& T = tables();
        const int S = BLK;
        std::vector<std::array<cf, NP>> hp((size_t)S);
        for (int t = 0; t < S; t++) for (int j = 0; j < NP; j++) hp[(size_t)t][(size_t)j] = Y[(size_t)t][(size_t)pilotCarrier(j)] * (T.pilotSign[t][j] ? 1.f : -1.f);
        cd acc = 0;
        for (int t = 1; t < S; t++) for (int j = 0; j < NP; j++) { const cf a = hp[(size_t)t][(size_t)j], b = hp[(size_t)t - 1][(size_t)j]; acc += cd(a.real(), a.imag()) * std::conj(cd(b.real(), b.imag())); }
        const double theta = std::abs(acc) > 1e-9 ? std::atan2(acc.imag(), acc.real()) : 0.0;
        for (int t = 0; t < S; t++) {
            const cf rot = cis(-theta * t);
            for (auto& v : Y[(size_t)t]) v *= rot;
            for (auto& v : hp[(size_t)t]) v *= rot;
        }
        std::vector<std::array<cf, NT>> c((size_t)S), cs((size_t)S);
        for (int t = 0; t < S; t++) for (int m = 0; m < NT; m++) { cf a(0, 0); for (int j = 0; j < NP; j++) a += T.W[m][j] * hp[(size_t)t][(size_t)j]; c[(size_t)t][(size_t)m] = a; }
        constexpr int HW = 4;                                    // channel smoothing: triangle over +-4 symbols
        for (int t = 0; t < S; t++) for (int m = 0; m < NT; m++) {
            cf a(0, 0); float ws = 0;
            for (int u = -HW; u <= HW; u++) { const int q = t + u; if (q < 0 || q >= S) continue; const float w = (float)(HW + 1 - std::abs(u)); a += c[(size_t)q][(size_t)m] * w; ws += w; }
            cs[(size_t)t][(size_t)m] = a / ws;
        }
        // noise from the pilots, signal from the channel, timing from its centre of mass
        double res = 0, sig = 0, cen = 0, cenw = 0;
        std::vector<std::array<cf, NC>> H((size_t)S);
        for (int t = 0; t < S; t++) {
            for (int kk = 0; kk < NC; kk++) { cf a(0, 0); for (int m = 0; m < NT; m++) a += T.B[kk][m] * cs[(size_t)t][(size_t)m]; H[(size_t)t][(size_t)kk] = a; sig += std::norm(a); }
            for (int j = 0; j < NP; j++) res += std::norm(hp[(size_t)t][(size_t)j] - H[(size_t)t][(size_t)pilotCarrier(j)]);
            for (int m = 0; m < NT; m++) { const double e = std::norm(cs[(size_t)t][(size_t)m]); cen += e * (TAU0 + TAUSTEP * m); cenw += e; }
        }
        double sigma2 = res / (S * NP) * 1.9 + 1e-9;   // the model fit absorbs part of the noise
        const double sigPow = sig / (S * NC);
        const double snrDb = 10 * std::log10(std::max(1e-9, sigPow / sigma2)) - 0.18 + 6.2;   // calibrated against AWGN at 12 dB: the pilots read the noise high (model fit, band edges)
        std::vector<float> llr((size_t)NBITS);
        for (int t = 0; t < S; t++) {
            int d = 0;
            for (int kk = 0; kk < NC; kk++) {
                if (kk % 4 == 0) continue;
                const cf yy = Y[(size_t)t][(size_t)kk], h = H[(size_t)t][(size_t)kk];
                const cf p = yy * std::conj(h);
                const double k = 2.8284271 / sigma2;
                const size_t b = (size_t)(t * ND + d) * 2; d++;
                llr[b] = (float)std::clamp(k * p.real(), -30.0, 30.0);
                llr[b + 1] = (float)std::clamp(k * p.imag(), -30.0, 30.0);
            }
        }
        // de-interleave
        std::vector<float> sentL((size_t)NBITS);
        for (int i = 0; i < NBITS; i++) sentL[(size_t)T.perm[(size_t)i]] = llr[(size_t)i];
        auto readInfo = [&](const std::vector<uint8_t>& hard, std::vector<uint8_t>& info) {
            info.assign((size_t)kInfoBytes, 0);
            for (int i = 0; i < INFO_BITS; i++) { const uint8_t bb = hard[(size_t)i] ^ T.white[(size_t)i]; info[(size_t)i / 8] |= (uint8_t)(bb << (7 - i % 8)); }
        };
        std::vector<Event> out;
        int iters = 0;
        auto tryFar = [&]() -> bool {
            const int pad = FAR_KB * FAR_Z - INFO_BITS, k = FAR_KB * FAR_Z;
            std::vector<float> dl((size_t)T.codeF->n(), 0.f);
            for (int s = 0; s < NBITS; s++) { const int idx = s < INFO_BITS ? s : s < NBITS - pad ? s + pad : s - (NBITS - pad); dl[(size_t)idx] += sentL[(size_t)s]; }
            for (int i = INFO_BITS; i < k; i++) dl[(size_t)i] = 60.f;   // known zeros
            std::vector<uint8_t> hard((size_t)T.codeF->n());
            const auto r2 = T.codeF->decodeFast(dl.data(), nullptr, hard.data(), 50);
            iters = r2.iterations;
            std::vector<uint8_t> info; Event e; e.kind = Event::Frame;
            if (!r2.converged) return false;
            readInfo(hard, info);
            if (!unpackSuper(info, e.s)) return false;
            e.ok = true; e.s.far = true; e.far = true; out.push_back(e);
            return true;
        };
        auto tryClear = [&]() -> bool {
            bool any = false;
            for (int c = 0; c < 2; c++) {
                std::vector<float> dl(sentL.begin() + (long)c * T.codeC->n(), sentL.begin() + (long)(c + 1) * T.codeC->n());
                std::vector<uint8_t> hard((size_t)T.codeC->n());
                const auto r2 = T.codeC->decodeFast(dl.data(), nullptr, hard.data(), 50);
                iters = std::max(iters, r2.iterations);
                Event e; e.kind = Event::Frame; e.far = false; e.half = c;
                std::vector<uint8_t> info;
                if (r2.converged) { readInfo(hard, info); e.ok = unpackSuper(info, e.s); }
                e.s.far = false;
                any = any || e.ok;
                out.push_back(e);
            }
            return any;
        };
        bool got;
        if (lastFar) { got = tryFar(); if (!got) { out.clear(); got = tryClear(); } }
        else { got = tryClear(); if (!got) { out.clear(); got = tryFar(); } }
        if (got) lastFar = out.size() == 1;
        else { out.clear(); const int n = lastFar ? 1 : 2; for (int c = 0; c < n; c++) { Event e; e.kind = Event::Frame; e.far = lastFar; e.half = c; out.push_back(e); } }
        bool end = false;
        for (auto& e : out) { e.snrDb = (float)snrDb; e.offsetHz = freq; e.ldpcIterations = iters; if (e.ok && e.s.end) end = true; }
        // follow the carrier and the clock (also when this one was lost, so a fade does not lose the lock)
        freq += 0.6 * theta / (2 * PI * SYM / 6000.0);
        const double centroid = cenw > 0 ? cen / cenw : 0.0;
        if (!tauInit) { tauAvg = tauRef = centroid; tauInit = true; } else tauAvg = 0.6 * tauAvg + 0.4 * centroid;
        long next = symStart + (long)BLK * SYM;
        if (tauAvg - tauRef > 1.5) { next++; tauAvg -= 1; } else if (tauAvg - tauRef < -1.5) { next--; tauAvg += 1; }
        // the transmitter puts a preamble and a training symbol before every RESYNC_BLOCKS-th block: step over it
        if (++blocksSince % RESYNC_BLOCKS == 0) next += PRE + SYM;
        symStart = next;
        Y.clear();
        lastSnr = snrDb;
        for (auto& e : out) ev.push_back(e);
        if (got) {
            bad = 0;
            if (end) { Event en; en.kind = Event::End; ev.push_back(en); restartSearch(symStart); }
        } else if (++bad >= kBadLimit) {
            Event lo; lo.kind = Event::Lost; ev.push_back(lo); restartSearch(symStart);
        }
    }

    void run() {
        for (;;) {
            if (st == Search) { const size_t before = ev.size(); (void)before; search(); if (st == Search) return; }
            else if (st == Fine) { fine(); if (st == Fine) return; }
            else {
                bool got = false;
                while (Y.size() < (size_t)BLK && symbol()) got = true;
                (void)got;
                if (Y.size() < (size_t)BLK) { trim(symStart - 64); return; }
                decodeBlock();
            }
        }
    }
};

Receiver::Receiver() : p_(std::make_unique<Impl>()) { tables(); }
Receiver::~Receiver() = default;
void Receiver::push(const cf* x, size_t n) {
    Impl& m = *p_;
    for (size_t i = 0; i < n; i++) m.pushSample(x[i]);
    m.run();
}
std::vector<Event> Receiver::take() { std::vector<Event> o; o.swap(p_->ev); return o; }
bool Receiver::locked() const { return p_->st == Impl::Track; }

}  // namespace dect2::narrow::lite
