// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// KA-NARROW Lite 2 (KAAL-Lite). See lite.h for the design.
#include "dect2/narrow/lite.h"
#include "dect2/kaalm/ldpc_long.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <deque>

namespace dect2::narrow::lite {
namespace detail { int fecKind = 0; }
namespace {

constexpr int PSP = 4;                                             // pilot spacing in carriers (on the two pilot symbols of a frame)
constexpr int N = 90, CP = 25, SYM = 115, NC = 37, NPL = (NC - 1) / PSP + 1, DEC = 8;
constexpr int FS = kFrameSymbols;                                  // symbols per frame
constexpr int kPilotSym[2] = {3, 7};                               // the symbols of a frame that carry pilots
constexpr int NBITS = 2 * (NC * FS - 2 * NPL);                     // coded bits of a frame: 552
constexpr int FAR_BITS = 224, CLEAR_BITS = 416;                    // info bits (28 and 52 bytes)
constexpr int PERIOD = 24, PREREP = 15, PRE = PERIOD * PREREP;     // preamble: 360 samples at 6 kHz
constexpr int W0 = CP - 3;                                         // the DFT window starts this far into the cyclic prefix
constexpr double kTauC = 12.5, kTauW = 22;                         // the channel is modelled as delays in 12.5 +- 11 samples (apparent delay in the DFT window)
constexpr int NG = 7;                                              // Wiener matrices for 7 noise levels
constexpr double kGam[NG] = {0.003, 0.01, 0.03, 0.1, 0.3, 1.0, 3.0};   // noise over signal per carrier
constexpr int NTAPS_FIR = 129;
constexpr double PI = 3.14159265358979323846;
constexpr double kSigmaFudge = 1.9, kSnrCal = 0.0;

struct Rng {
    uint32_t s;
    explicit Rng(uint32_t seed) : s(seed ? seed : 1u) {}
    uint32_t next() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
};
using cd = std::complex<double>;

// ---------------------------------------------------------------- forward error correction
// 0: tail-biting convolutional code, K 7, rate 1/3 (Far) or 1/2 (Clear), punctured evenly to 544 bits, soft Viterbi around the circle
constexpr int kG[3] = {0133, 0171, 0165};
inline int par(unsigned v) { return __builtin_popcount(v) & 1; }
struct ConvCode {
    int L, R, M;                      // info bits, outputs per bit, mother bits
    std::vector<int> keep;            // mother index of each sent bit
    ConvCode(int l, int r) : L(l), R(r), M(l * r) {
        keep.resize((size_t)NBITS);
        for (int i = 0; i < NBITS; i++) keep[(size_t)i] = (int)(((long)i * M + M / 2) / NBITS);
    }
    void encode(const uint8_t* u, uint8_t* sent) const {
        std::vector<uint8_t> m((size_t)M);
        unsigned st = 0;
        for (int k = 0; k < 6; k++) st |= (unsigned)u[L - 1 - k] << (5 - k);
        for (int i = 0; i < L; i++) {
            const unsigned reg = ((unsigned)u[i] << 6) | st;
            for (int g = 0; g < R; g++) m[(size_t)(i * R + g)] = (uint8_t)par(reg & (unsigned)kG[g]);
            st = reg >> 1;
        }
        for (int i = 0; i < NBITS; i++) sent[i] = m[(size_t)keep[(size_t)i]];
    }
    bool decode(const float* llr, uint8_t* u) const {
        std::vector<float> m((size_t)M, 0.f);
        for (int i = 0; i < NBITS; i++) m[(size_t)keep[(size_t)i]] = llr[i];
        const int W = std::min(L, 48), steps = L + 2 * W;
        std::vector<uint8_t> dec((size_t)steps * 64);
        float pm[64] = {}, nm[64];
        for (int s = 0; s < steps; s++) {
            const int i = ((s - W) % L + L) % L;
            for (int x = 0; x < 64; x++) nm[x] = -1e30f;
            for (unsigned st = 0; st < 64; st++) for (unsigned b = 0; b < 2; b++) {
                const unsigned reg = (b << 6) | st, ns = reg >> 1;
                float br = 0;
                for (int g = 0; g < R; g++) { const float l = m[(size_t)(i * R + g)]; br += par(reg & (unsigned)kG[g]) ? -l : l; }
                const float v = pm[st] + br;
                if (v > nm[ns]) { nm[ns] = v; dec[(size_t)s * 64 + ns] = (uint8_t)(st & 1u) | (uint8_t)(b << 1); }   // the dropped oldest bit and the input
            }
            float mx = -1e30f; for (int x = 0; x < 64; x++) mx = std::max(mx, nm[x]);
            for (int x = 0; x < 64; x++) pm[x] = nm[x] - mx;
        }
        int bs = 0; for (int x = 1; x < 64; x++) if (pm[x] > pm[bs]) bs = x;
        std::vector<uint8_t> path((size_t)steps);
        unsigned st = (unsigned)bs;
        for (int s = steps - 1; s >= 0; s--) {
            const uint8_t d = dec[(size_t)s * 64 + st];
            path[(size_t)s] = (d >> 1) & 1;
            st = ((st << 1) & 63u) | (d & 1u);
        }
        for (int i = 0; i < L; i++) u[i] = path[(size_t)(W + i)];
        return true;
    }
};
// 1: short LDPC (Z 24, n 576): info shortened with known zeros, the last 16 parity bits punctured, 544 sent
struct LdpcFec {
    int L, kb, K;
    std::shared_ptr<const kaalm::LdpcLong> code;
    LdpcFec(int l, int b) : L(l), kb(b), K(b * 24), code(std::make_shared<kaalm::LdpcLong>(b, 24, 1u)) {}
    void encode(const uint8_t* u, uint8_t* sent) const {
        std::vector<uint8_t> in((size_t)K, 0), cw((size_t)code->n());
        for (int i = 0; i < L; i++) in[(size_t)i] = u[i];
        code->encode(in.data(), cw.data());
        for (int i = 0; i < NBITS; i++) sent[i] = cw[(size_t)(i < L ? i : i - L + K)];
    }
    bool decode(const float* llr, uint8_t* u) const {
        std::vector<float> dl((size_t)code->n(), 0.f);
        for (int i = 0; i < NBITS; i++) dl[(size_t)(i < L ? i : i - L + K)] = llr[i];
        for (int i = L; i < K; i++) dl[(size_t)i] = 60.f;
        std::vector<uint8_t> hard((size_t)code->n());
        const auto r = code->decodeFast(dl.data(), nullptr, hard.data(), 50);
        for (int i = 0; i < L; i++) u[i] = hard[(size_t)i];
        return r.converged;
    }
};

// Wiener interpolation: the channel H(k) is modelled as delays uniform in kTauC +- kTauW/2 samples, so H(k+d) H*(k) has the correlation R(d). From the pilots
// (every 4th carrier) or a symbol with all carriers known, one matrix per noise level gives H on all carriers.
struct Wiener {
    std::vector<cf> A[NG];             // NC x NPL, from the pilot carriers
    std::vector<cf> B[NG];             // NC x NC, from all carriers
    double cA[NG], cB[NG];             // residual power at the observed carriers over the noise power, when the model is right
};
inline cd priorR(int d) {
    const double x = PI * d * kTauW / N;
    const double s = d == 0 ? 1.0 : std::sin(x) / x;
    const double ph = -2 * PI * d * kTauC / N;
    return cd(std::cos(ph), std::sin(ph)) * s;
}
// y (m x m) is inverted in place (Gauss-Jordan, partial pivoting)
void invert(std::vector<cd>& m, int n) {
    std::vector<cd> g((size_t)n * 2 * n, 0.0);
    for (int i = 0; i < n; i++) { for (int j = 0; j < n; j++) g[(size_t)i * 2 * n + j] = m[(size_t)i * n + j]; g[(size_t)i * 2 * n + n + i] = 1.0; }
    for (int c = 0; c < n; c++) {
        int pv = c; for (int r = c + 1; r < n; r++) if (std::abs(g[(size_t)r * 2 * n + c]) > std::abs(g[(size_t)pv * 2 * n + c])) pv = r;
        for (int k = 0; k < 2 * n; k++) std::swap(g[(size_t)c * 2 * n + k], g[(size_t)pv * 2 * n + k]);
        const cd d = g[(size_t)c * 2 * n + c];
        for (int k = 0; k < 2 * n; k++) g[(size_t)c * 2 * n + k] /= d;
        for (int r = 0; r < n; r++) if (r != c) { const cd f = g[(size_t)r * 2 * n + c]; if (f != cd(0)) for (int k = 0; k < 2 * n; k++) g[(size_t)r * 2 * n + k] -= f * g[(size_t)c * 2 * n + k]; }
    }
    for (int i = 0; i < n; i++) for (int j = 0; j < n; j++) m[(size_t)i * n + j] = g[(size_t)i * 2 * n + n + j];
}
// obs: carriers observed (m of them); fills M (NC x m) = Rkp (Rpp + gam I)^-1 and the residual factor
void wienerFor(const std::vector<int>& obs, double gam, std::vector<cf>& M, double& cres) {
    const int m = (int)obs.size();
    std::vector<cd> Rpp((size_t)m * m), Inv;
    for (int i = 0; i < m; i++) for (int j = 0; j < m; j++) Rpp[(size_t)i * m + j] = priorR(obs[(size_t)i] - obs[(size_t)j]) + (i == j ? gam : 0.0);
    Inv = Rpp; invert(Inv, m);
    M.assign((size_t)NC * m, cf(0, 0));
    for (int k = 0; k < NC; k++) for (int j = 0; j < m; j++) {
        cd s = 0; for (int i = 0; i < m; i++) s += priorR(k - obs[(size_t)i]) * Inv[(size_t)i * m + j];
        M[(size_t)k * m + j] = cf((float)s.real(), (float)s.imag());
    }
    // S (m x m) = the rows of M at the observed carriers; the residual (I - S)(h + n): trace of (I-S)(Rpp + gam I)(I-S)^H / m / gam
    std::vector<cd> IS((size_t)m * m);
    for (int i = 0; i < m; i++) for (int j = 0; j < m; j++) IS[(size_t)i * m + j] = (i == j ? 1.0 : 0.0) - cd(M[(size_t)obs[(size_t)i] * m + j].real(), M[(size_t)obs[(size_t)i] * m + j].imag());
    double tr = 0;
    for (int i = 0; i < m; i++) for (int a = 0; a < m; a++) for (int b = 0; b < m; b++) tr += (IS[(size_t)i * m + a] * Rpp[(size_t)a * m + b] * std::conj(IS[(size_t)i * m + b])).real();
    cres = tr / m / gam;
}

struct Tables {
    std::vector<cf> pre;               // one period of the preamble, unit power
    std::vector<cf> train[2];          // the training symbols with prefix (0 Far, 1 Clear), SYM samples
    std::vector<float> trainX[2];
    std::vector<int> perm;
    std::vector<uint8_t> white;
    uint8_t pilotSign[2][NPL];
    std::vector<cf> tw;                // e^{-j 2 pi k n / N}, [carrier kk][n]
    std::vector<float> fir;
    Wiener wn;
    ConvCode convF{FAR_BITS, 3}, convC{CLEAR_BITS, 2};
    LdpcFec ldpcF{FAR_BITS, 10}, ldpcC{CLEAR_BITS, 18};
    float symAmp;
};

inline bool isPilotSym(int t) { return t == kPilotSym[0] || t == kPilotSym[1]; }
inline bool isPilot(int kk, int t) { return isPilotSym(t) && kk % PSP == 0; }
inline int pilotIdx(int t) { return t == kPilotSym[0] ? 0 : 1; }
inline double kOf(int kk) { return kk - 18; }

void symbolTime(float amp, const float* X, const cf* Xc, std::vector<cf>& out) {
    std::vector<cf> z((size_t)N);
    for (int n = 0; n < N; n++) {
        cd a = 0;
        for (int kk = 0; kk < NC; kk++) {
            const cf x = Xc ? Xc[kk] : cf(X[kk], 0);
            if (x == cf(0, 0)) continue;
            const double ph = 2 * PI * kOf(kk) * n / N;
            a += cd(x.real(), x.imag()) * cd(std::cos(ph), std::sin(ph));
        }
        z[(size_t)n] = cf((float)a.real() * amp, (float)a.imag() * amp);
    }
    out.resize((size_t)SYM);
    for (int i = 0; i < CP; i++) out[(size_t)i] = z[(size_t)(N - CP + i)];
    for (int i = 0; i < N; i++) out[(size_t)(CP + i)] = z[(size_t)i];
}

const Tables& tables() {
    static const Tables T = [] {
        Tables t;
        t.symAmp = 1.0f / std::sqrt((float)NC);
        t.pre.assign((size_t)PERIOD, cf(0, 0));
        double pw = 0;
        for (int n = 0; n < PERIOD; n++) {
            cd a = 0;
            for (int j = -4; j <= 4; j++) { const double ph = PI * j * j / 9.0 + 2 * PI * j * n / PERIOD; a += cd(std::cos(ph), std::sin(ph)); }
            t.pre[(size_t)n] = cf((float)a.real(), (float)a.imag());
            pw += std::norm(a);
        }
        const float g = (float)(1.0 / std::sqrt(pw / PERIOD));
        for (auto& v : t.pre) v *= g;
        for (int w = 0; w < 2; w++) {
            Rng r(w ? 0x51a7u : 0x7a11u);
            t.trainX[w].resize((size_t)NC);
            for (int i = 0; i < NC; i++) t.trainX[w][(size_t)i] = (r.next() >> 7) & 1 ? 1.f : -1.f;
            symbolTime(t.symAmp, t.trainX[w].data(), nullptr, t.train[w]);
        }
        t.perm.resize((size_t)NBITS);
        for (int i = 0; i < NBITS; i++) t.perm[(size_t)i] = i;
        Rng rp(0xc0debeefu);
        for (int i = NBITS - 1; i > 0; i--) std::swap(t.perm[(size_t)i], t.perm[rp.next() % (uint32_t)(i + 1)]);
        t.white.resize((size_t)CLEAR_BITS);
        Rng rw(0x5eed1234u);
        for (auto& b : t.white) b = (uint8_t)((rw.next() >> 9) & 1);
        Rng rs(0xa5a5u);
        for (int s = 0; s < 2; s++) for (int j = 0; j < NPL; j++) t.pilotSign[s][j] = (uint8_t)((rs.next() >> 11) & 1);
        t.tw.resize((size_t)NC * N);
        for (int kk = 0; kk < NC; kk++) for (int n = 0; n < N; n++) { const double ph = -2 * PI * kOf(kk) * n / N; t.tw[(size_t)kk * N + n] = cf((float)std::cos(ph), (float)std::sin(ph)); }
        t.fir.resize((size_t)NTAPS_FIR);
        const double fc = 2900.0 / 48000.0; double sum = 0;
        for (int j = 0; j < NTAPS_FIR; j++) {
            const double x = j - (NTAPS_FIR - 1) / 2.0;
            const double s = x == 0 ? 2 * fc : std::sin(2 * PI * fc * x) / (PI * x);
            const double w = 0.42 - 0.5 * std::cos(2 * PI * j / (NTAPS_FIR - 1)) + 0.08 * std::cos(4 * PI * j / (NTAPS_FIR - 1));
            t.fir[(size_t)j] = (float)(s * w); sum += s * w;
        }
        for (auto& v : t.fir) v = (float)(v / sum);
        std::vector<int> pc, all;
        for (int j = 0; j < NPL; j++) pc.push_back(j * PSP);
        for (int k = 0; k < NC; k++) all.push_back(k);
        for (int gi = 0; gi < NG; gi++) { wienerFor(pc, kGam[gi], t.wn.A[gi], t.wn.cA[gi]); wienerFor(all, kGam[gi], t.wn.B[gi], t.wn.cB[gi]); }
        return t;
    }();
    return T;
}

inline cf cis(double ph) { return cf((float)std::cos(ph), (float)std::sin(ph)); }

void fecEncode(bool far, const uint8_t* u, uint8_t* sent) {
    const Tables& T = tables();
    if (detail::fecKind == 1) (far ? T.ldpcF : T.ldpcC).encode(u, sent); else (far ? T.convF : T.convC).encode(u, sent);
}
bool fecDecode(bool far, const float* llr, uint8_t* u) {
    const Tables& T = tables();
    return detail::fecKind == 1 ? (far ? T.ldpcF : T.ldpcC).decode(llr, u) : (far ? T.convF : T.convC).decode(llr, u);
}

}  // namespace

// ---------------------------------------------------------------- packing
std::vector<uint8_t> packFrame(const Frame& f) {
    const int nd = f.far ? kFarData : kClearData, nb = nd + 4;
    std::vector<uint8_t> b((size_t)nb, 0);
    b[0] = (uint8_t)((f.end ? 1 : 0) | (f.voice ? 2 : 0) | ((f.seq & 63) << 2));
    b[1] = f.side;
    for (size_t i = 0; i < f.data.size() && i < (size_t)nd; i++) b[2 + i] = f.data[i];
    const uint16_t c = crc16(b.data(), (size_t)(nb - 2));
    b[(size_t)nb - 2] = (uint8_t)(c >> 8); b[(size_t)nb - 1] = (uint8_t)c;
    return b;
}
bool unpackFrame(const std::vector<uint8_t>& b, Frame& f) {
    if (b.size() != (size_t)kFarData + 4 && b.size() != (size_t)kClearData + 4) return false;
    const int nb = (int)b.size();
    const uint16_t c = crc16(b.data(), (size_t)(nb - 2));
    if (b[(size_t)nb - 2] != (uint8_t)(c >> 8) || b[(size_t)nb - 1] != (uint8_t)c) return false;
    f.far = nb == kFarData + 4;
    f.end = b[0] & 1; f.voice = (b[0] >> 1) & 1; f.seq = (uint8_t)(b[0] >> 2);
    f.side = b[1];
    f.data.assign(b.begin() + 2, b.begin() + (nb - 2));
    return true;
}

// ---------------------------------------------------------------- side carousel
uint8_t sideByte(const std::string& msg, uint8_t msgId, uint8_t seq) {
    const int len = (int)std::min<size_t>(msg.size(), 60);
    const int last = std::max(0, (len + 14) / 15 - 1);
    const int pos = seq & 15, page = ((seq >> 4) & 3) % (last + 1);
    if (pos == 0) return (uint8_t)(((msgId & 15) << 4) | (last << 2));
    const int i = page * 15 + pos - 1;
    return i < len ? (uint8_t)msg[(size_t)i] : (uint8_t)0;
}
void SideReader::reset() { *this = SideReader(); }
bool SideReader::push(uint8_t seq, uint8_t side) {
    const int pos = seq & 15, pg = (seq >> 4) & 3;
    if (pos == 0) {
        const int id = side >> 4;
        if (id != id_) { id_ = id; done_ = false; msg_.clear(); for (auto& m : mask_) m = 0; }
        last_ = (side >> 2) & 3;
    } else if (id_ >= 0) {
        const int page = pg % (last_ + 1);
        page_[page][pos - 1] = side; mask_[page] |= (uint16_t)(1u << (pos - 1));
    } else return false;
    if (done_) return false;
    for (int p = 0; p <= last_; p++) if (mask_[p] != 0x7fff) return false;
    msg_.clear();
    for (int p = 0; p <= last_; p++) for (int i = 0; i < 15; i++) msg_ += (char)page_[p][i];
    while (!msg_.empty() && msg_.back() == 0) msg_.pop_back();
    done_ = true;
    return true;
}

// ---------------------------------------------------------------- transmitter
struct Modulator::Impl {
    std::deque<cf> hist;        // the last 17 inputs at 6 kHz, newest first
    uint64_t idx = 0;
    int frames = 0;
    bool far = true;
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
Modulator::Modulator() : p_(std::make_unique<Impl>()) { tables(); }
Modulator::~Modulator() = default;

std::vector<cf> Modulator::start(bool far) {
    const Tables& T = tables();
    p_->frames = 0; p_->far = far;
    std::vector<cf> x;
    for (int r = 0; r < PREREP; r++) x.insert(x.end(), T.pre.begin(), T.pre.end());
    x.insert(x.end(), T.train[far ? 0 : 1].begin(), T.train[far ? 0 : 1].end());
    return p_->up(x);
}
std::vector<cf> Modulator::finish() { return p_->up(std::vector<cf>(17, cf(0, 0))); }

std::vector<cf> Modulator::frame(const Frame& fin) {
    const Tables& T = tables();
    const bool far = p_->far;
    Frame f = fin; f.far = far;
    const std::vector<uint8_t> info = packFrame(f);
    const int L = far ? FAR_BITS : CLEAR_BITS;
    std::vector<uint8_t> u((size_t)L), sent((size_t)NBITS), tx((size_t)NBITS);
    for (int i = 0; i < L; i++) u[(size_t)i] = (uint8_t)(((info[(size_t)i / 8] >> (7 - i % 8)) & 1) ^ T.white[(size_t)i]);
    fecEncode(far, u.data(), sent.data());
    for (int i = 0; i < NBITS; i++) tx[(size_t)i] = sent[(size_t)T.perm[(size_t)i]];
    std::vector<cf> x, sym;
    if (p_->frames > 0 && p_->frames % kFramesPerSync == 0) {   // the sync pair: a periodic symbol, then the training symbol
        std::vector<cf> per((size_t)SYM);
        for (int i = 0; i < SYM; i++) per[(size_t)i] = T.pre[(size_t)(i % PERIOD)];
        x = per;
        x.insert(x.end(), T.train[far ? 0 : 1].begin(), T.train[far ? 0 : 1].end());
    }
    p_->frames++;
    const float r2 = 0.70710678f;
    int bitAt = 0;
    for (int t = 0; t < FS; t++) {
        cf X[NC];
        for (int kk = 0; kk < NC; kk++) {
            if (isPilot(kk, t)) X[kk] = cf(T.pilotSign[pilotIdx(t)][kk / PSP] ? 1.f : -1.f, 0);
            else {
                const size_t b = (size_t)(bitAt) * 2; bitAt++;
                X[kk] = cf((1.f - 2.f * tx[b]) * r2, (1.f - 2.f * tx[b + 1]) * r2);
            }
        }
        symbolTime(T.symAmp, nullptr, X, sym);
        x.insert(x.end(), sym.begin(), sym.end());
    }
    return p_->up(x);
}

// ---------------------------------------------------------------- receiver
struct Receiver::Impl {
    std::vector<cf> ring = std::vector<cf>((size_t)NTAPS_FIR, cf(0, 0));
    size_t rp = 0; uint64_t n48 = 0;
    std::vector<cf> r; long base = 0;
    long avail() const { return base + (long)r.size(); }
    cf at(long i) const { return i < base || i >= avail() ? cf(0, 0) : r[(size_t)(i - base)]; }
    enum St { Search, Fine, Track } st = Search;
    long t0 = 0, tpos = 0;
    // two Schmidl-Cox detectors at lag 24: short (91 products, the sync pair) and long (288, the preamble)
    struct Det { int lw; double thr; int edge; cd P = 0; double E = 0, Mmax = 0; long tLast = 0, tAt = 0; cd Pmax = 0; bool on = false; };
    Det det[2] = {{91, 0.20, 27}, {288, 0.04, 84}};
    long eEst = 0; double fEst = 0; bool longPre = false;
    // tracking
    // dft phase = fPh0 + 2 pi freq (n - fWs0) / 6000: continuous when freq is corrected
    long symStart = 0; double freq = 0; long fWs0 = 0; double fPh0 = 0;   int bad = 0; double tauAvg = kTauC; bool tauInit = false;
    bool far = true; int frameNo = 0;
    std::vector<std::array<cf, NC>> Y;
    std::array<cf, NC> Hprev{};                 // the channel at the symbol before the frame (training symbol, or the last pilot symbol of the frame before)
    bool syncDone = false;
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

    void resetDet() { for (auto& d : det) { d.P = 0; d.E = 0; d.Mmax = 0; d.on = false; } }
    void search() {
        while (tpos < avail()) {
            const long t = tpos;
            auto rr = [&](long i) { return i < t0 ? cf(0, 0) : at(i); };
            tpos++;
            const cf a = rr(t), b = rr(t - PERIOD);
            for (int k = 0; k < 2; k++) {
                Det& d = det[k];
                const cf c = rr(t - d.lw), e = rr(t - d.lw - PERIOD);
                d.P += cd(a.real(), a.imag()) * std::conj(cd(b.real(), b.imag())) - cd(c.real(), c.imag()) * std::conj(cd(e.real(), e.imag()));
                d.E += 0.5 * (std::norm(a) + std::norm(b) - std::norm(c) - std::norm(e));
                if (d.E < 1e-9) { d.P = 0; d.E = 0; d.on = false; d.Mmax = 0; continue; }
                const double M = std::norm(d.P) / (d.E * d.E);
                if (M > d.thr) {
                    if (!d.on) { d.on = true; d.Mmax = 0; }
                    if (M > d.Mmax) { d.Mmax = M; d.Pmax = d.P; }
                    if (M >= 0.5 * d.Mmax) d.tLast = t;
                }
                if (d.on && t - d.tLast > 12) {
                    eEst = d.tLast - d.edge;
                    fEst = std::atan2(d.Pmax.imag(), d.Pmax.real()) / (2 * PI * PERIOD / 6000.0);
                    longPre = k == 1;
                    st = Fine; return;
                }
            }
        }
        trim(tpos - 600);
    }
    void restartSearch(long from) { st = Search; t0 = from; tpos = from; resetDet(); Y.clear(); }

    // DFT of the symbol that starts at s (prefix included), derotated by f
    void dft(long s, double f, std::array<cf, NC>& y) const {
        const Tables& T = tables();
        std::vector<cf> z((size_t)N);
        const long ws = s + W0;
        cd rot = std::polar(1.0, -(fPh0 + 2 * PI * f * (double)(ws - fWs0) / 6000.0)); const cd step = std::polar(1.0, -2 * PI * f / 6000.0);
        for (int n = 0; n < N; n++) { const cf v = at(ws + n); z[(size_t)n] = cf((float)(v.real() * rot.real() - v.imag() * rot.imag()), (float)(v.real() * rot.imag() + v.imag() * rot.real())); rot *= step; }
        for (int kk = 0; kk < NC; kk++) { cf a(0, 0); const cf* w = &T.tw[(size_t)kk * N]; for (int n = 0; n < N; n++) a += z[(size_t)n] * w[n]; y[(size_t)kk] = a; }
    }

    // Wiener estimate of the channel on all carriers. q: observations (NPL pilots, or NC with all known); returns the noise power per carrier
    static double smooth(const std::vector<cf>& q, bool full, std::array<cf, NC>& H) {
        const Tables& T = tables();
        const int m = full ? NC : NPL;
        double sig = 0; for (const cf& v : q) sig += std::norm(v);
        sig /= m;
        int gi = 3; double s2 = sig * kGam[gi];
        for (int pass = 0; pass < 2; pass++) {
            const std::vector<cf>& M = full ? T.wn.B[gi] : T.wn.A[gi];
            for (int k = 0; k < NC; k++) { cf a(0, 0); for (int j = 0; j < m; j++) a += M[(size_t)k * m + j] * q[(size_t)j]; H[(size_t)k] = a; }
            double res = 0;
            for (int j = 0; j < m; j++) res += std::norm(q[(size_t)j] - H[(size_t)(full ? j : j * PSP)]);
            res /= m;
            s2 = res / (full ? T.wn.cB[gi] : T.wn.cA[gi]);
            const double g = s2 / std::max(1e-12, sig - s2);       // noise over signal per carrier
            int ng = 0; while (ng < NG - 1 && kGam[ng] < g * 0.9) ng++;
            if (ng == gi) break;
            gi = ng;
        }
        return std::max(s2, 1e-12);
    }
    void trainChannel(const std::array<cf, NC>& yt, int which, std::array<cf, NC>& H, double* s2 = nullptr) const {
        const Tables& T = tables();
        std::vector<cf> q((size_t)NC);
        for (int k = 0; k < NC; k++) q[(size_t)k] = yt[(size_t)k] * T.trainX[which][(size_t)k];
        const double v = smooth(q, true, H);
        if (s2) *s2 = v;
    }
    // power-delay profile from observations (carriers kk[j], values q[j]); middle of the span above 15 % of the peak
    static double profileMid(const cf* q, const int* kk, int m, int lo, int hi) {
        std::vector<double> p((size_t)(hi - lo + 1));
        double pm = 0;
        for (int tau = lo; tau <= hi; tau++) {
            cd a = 0; for (int j = 0; j < m; j++) { const double ph = 2 * PI * kOf(kk[j]) * tau / N; a += cd(q[j].real(), q[j].imag()) * cd(std::cos(ph), std::sin(ph)); }
            p[(size_t)(tau - lo)] = std::norm(a); pm = std::max(pm, p[(size_t)(tau - lo)]);
        }
        int first = -1, last = -1;
        for (int tau = lo; tau <= hi; tau++) if (p[(size_t)(tau - lo)] > 0.15 * pm) { if (first < 0) first = tau; last = tau; }
        return first < 0 ? kTauC : 0.5 * (first + last);
    }

    void fine() {
        const Tables& T = tables();
        const long s0 = eEst + 1;
        if (avail() < s0 + 50 + SYM + 8) return;
        double f0 = fEst;
        double bestC = -1; long bestS = 0; int which = 0;
        auto derot = [&](long i, double f) { return at(i) * cis(-2 * PI * f * (double)i / 6000.0); };
        for (int w = 0; w < 2; w++) {
            double Et = 0; for (const cf& v : T.train[w]) Et += std::norm(v);
            for (long s = s0 - 50; s <= s0 + 50; s++) {
                cd c = 0; double er = 0;
                for (int m = 0; m < SYM; m++) { const cf v = derot(s + m, f0); c += cd(v.real(), v.imag()) * std::conj(cd(T.train[w][(size_t)m].real(), T.train[w][(size_t)m].imag())); er += std::norm(v); }
                const double C = std::norm(c) / (Et * er + 1e-12);
                if (C > bestC) { bestC = C; bestS = s; which = w; }
            }
        }
        if (getenv("DBGF")) fprintf(stderr, "fine: bestC %.3f bestS-s0 %ld which %d longPre %d f0 %.1f\n", bestC, bestS - s0, which, (int)longPre, f0);
        if (bestC < 0.17) { restartSearch(tpos); return; }
        if (longPre) {
            const long pre0 = bestS - PRE;
            cd q = 0;
            for (long u = pre0 + 150; u < pre0 + PRE - 8; u++) { const cf a = derot(u, f0), b = derot(u - 120, f0); q += cd(a.real(), a.imag()) * std::conj(cd(b.real(), b.imag())); }
            f0 += std::atan2(q.imag(), q.real()) / (2 * PI * 120 / 6000.0);
        }
        fWs0 = 0; fPh0 = 0;
        // put the middle of the delay profile of the training symbol (all carriers known) in the middle of the guard
        {
            std::array<cf, NC> yk; dft(bestS, f0, yk);
            cf q[NC]; int kk[NC];
            for (int k = 0; k < NC; k++) { q[k] = yk[(size_t)k] * T.trainX[which][(size_t)k]; kk[k] = k; }
            const double mid = profileMid(q, kk, NC, -30, 60);
            bestS += std::clamp<long>(std::lround(mid - kTauC), -16, 16);
        }
        std::array<cf, NC> yt; dft(bestS, f0, yt);
        far = which == 0;
        trainChannel(yt, which, Hprev);
        freq = f0; symStart = bestS + SYM; bad = 0; frameNo = 0; tauInit = false; tauAvg = kTauC; Y.clear(); syncDone = false;
        Event e; e.kind = Event::Start; e.far = far; e.offsetHz = freq; e.sample = n48; ev.push_back(e);
        st = Track;
    }

    // the next symbol of the frame being collected
    bool symbol() {
        const Tables& T = tables();
        if (Y.empty() && frameNo > 0 && frameNo % kFramesPerSync == 0 && !syncDone) {
            // the sync pair: skip the periodic symbol, take the training symbol as the channel before the frame
            if (avail() < symStart + 2 * SYM + W0 + N + 4) return false;
            std::array<cf, NC> yt; dft(symStart + SYM, freq, yt);
            trainChannel(yt, far ? 0 : 1, Hprev);
            symStart += 2 * SYM; syncDone = true;
        }
        const int t = (int)Y.size();
        const long s = symStart + (long)t * SYM;
        if (avail() < s + W0 + N + 2) return false;
        std::array<cf, NC> y; dft(s, freq, y);
        Y.push_back(y);
        return true;
    }

    void decodeFrame() {
        const Tables& T = tables();
        // channel at the two pilot symbols
        std::array<cf, NC> Hp[2];
        double s2sum = 0;
        for (int i = 0; i < 2; i++) {
            std::vector<cf> q((size_t)NPL);
            for (int j = 0; j < NPL; j++) q[(size_t)j] = Y[(size_t)kPilotSym[i]][(size_t)(j * PSP)] * (T.pilotSign[i][j] ? 1.f : -1.f);
            s2sum += smooth(q, false, Hp[i]);
        }
        const double sigma2 = s2sum / 2 * kSigmaFudge + 1e-9;
        // phase change per symbol between the three channel samples (carrier offset left, and the drift of the fade)
        auto turn = [&](const std::array<cf, NC>& a, const std::array<cf, NC>& b) { cd acc = 0; for (int k = 0; k < NC; k++) acc += cd(b[(size_t)k].real(), b[(size_t)k].imag()) * std::conj(cd(a[(size_t)k].real(), a[(size_t)k].imag())); return acc; };
        const cd c0 = turn(Hprev, Hp[0]), c1 = turn(Hp[0], Hp[1]);
        const double th0 = std::atan2(c0.imag(), c0.real()) / (kPilotSym[0] + 1), th1 = std::atan2(c1.imag(), c1.real()) / (kPilotSym[1] - kPilotSym[0]);
        const cd cm = c0 / (std::abs(c0) + 1e-12) + c1 / (std::abs(c1) + 1e-12);
        const double thAvg = std::atan2(cm.imag(), cm.real()) / 4.0;
        double sig = 0;
        std::vector<float> llr((size_t)NBITS);
        int bitAt = 0;
        for (int t = 0; t < FS; t++) {
            std::array<cf, NC> H;
            if (isPilotSym(t)) H = Hp[pilotIdx(t)];
            else {
                const bool first = t < kPilotSym[0];
                const std::array<cf, NC>& A = first ? Hprev : Hp[0];
                const std::array<cf, NC>& B = first ? Hp[0] : Hp[1];
                const int ta = first ? -1 : kPilotSym[0], tb = first ? kPilotSym[0] : kPilotSym[1];
                const double th = getenv("NOTH") ? 0.0 : first ? th0 : th1, w = (double)(t - ta) / (tb - ta);
                const cf ra = cis(th * (t - ta)), rb = cis(-th * (tb - t));
                for (int k = 0; k < NC; k++) H[(size_t)k] = (1.f - (float)w) * A[(size_t)k] * ra + (float)w * B[(size_t)k] * rb;
            }
            for (int kk = 0; kk < NC; kk++) {
                sig += std::norm(H[(size_t)kk]);
                if (isPilot(kk, t)) continue;
                const cf p = Y[(size_t)t][(size_t)kk] * std::conj(H[(size_t)kk]);
                const double k = 2.8284271 / sigma2;
                const size_t b = (size_t)bitAt * 2; bitAt++;
                llr[b] = (float)std::clamp(k * p.real(), -30.0, 30.0);
                llr[b + 1] = (float)std::clamp(k * p.imag(), -30.0, 30.0);
            }
        }
        const double snrDb = 10 * std::log10(std::max(1e-9, sig / (FS * NC) / sigma2)) + kSnrCal;
        if (getenv("DBGD")) { double p0 = 0, p1 = 0; for (int k = 0; k < NC; k++) { p0 += std::norm(Hp[0][(size_t)k]); p1 += std::norm(Hp[1][(size_t)k]); }
            fprintf(stderr, "fr %d s2 %.4g P0 %.3g P1 %.3g th0 %.2f th1 %.2f", frameNo, sigma2, p0 / NC, p1 / NC, th0, th1); }
        std::vector<float> sentL((size_t)NBITS);
        for (int i = 0; i < NBITS; i++) sentL[(size_t)T.perm[(size_t)i]] = llr[(size_t)i];
        const int L = far ? FAR_BITS : CLEAR_BITS;
        std::vector<uint8_t> u((size_t)L);
        fecDecode(far, sentL.data(), u.data());
        std::vector<uint8_t> info((size_t)L / 8, 0);
        for (int i = 0; i < L; i++) { const uint8_t bb = u[(size_t)i] ^ T.white[(size_t)i]; info[(size_t)i / 8] |= (uint8_t)(bb << (7 - i % 8)); }
        Event e; e.kind = Event::Frame; e.far = far; e.snrDb = (float)snrDb; e.offsetHz = freq; e.sample = n48;
        e.ok = unpackFrame(info, e.f);
        if (e.ok) e.f.far = far;
        // follow the carrier and the clock (a lost frame, a fade, gives no trustworthy estimate)
        if (getenv("DBGD")) fprintf(stderr, " ok %d freq %.2f tau %.1f\n", (int)e.ok, freq, tauAvg);
        const double dTheta = getenv("NOFREQ") ? 0.0 : e.ok ? 0.5 * thAvg : 0.0;
        long next = symStart + (long)FS * SYM;
        int shiftNow = 0;
        if (e.ok) {
            cf q[NPL]; int kk[NPL];
            for (int j = 0; j < NPL; j++) { q[j] = Y[(size_t)kPilotSym[1]][(size_t)(j * PSP)] * (T.pilotSign[1][j] ? 1.f : -1.f); kk[j] = j * PSP; }
            const double mid = profileMid(q, kk, NPL, 2, 24);
            if (!tauInit) { tauAvg = mid; tauInit = true; } else tauAvg += 0.08 * (mid - tauAvg);
            if (getenv("NOTAU")) {} else if (tauAvg - kTauC > 3.0) { shiftNow = 1; tauAvg -= 1; } else if (tauAvg - kTauC < -3.0) { shiftNow = -1; tauAvg += 1; }
        }
        next += shiftNow;
        fPh0 += 2 * PI * freq * (double)(next - fWs0) / 6000.0; fWs0 = next;
        freq += dTheta / (2 * PI * SYM / 6000.0);
        // the channel after this frame, as seen from the next window position (a window later by d turns every delay down by d)
        Hprev = Hp[1];
        if (shiftNow) for (int k = 0; k < NC; k++) Hprev[(size_t)k] *= cis(2 * PI * kOf(k) * shiftNow / N);
        symStart = next;
        Y.clear();
        frameNo++; syncDone = false;
        ev.push_back(e);
        if (e.ok) {
            bad = 0;
            if (e.f.end) { Event en; en.kind = Event::End; en.far = far; en.sample = n48; ev.push_back(en); restartSearch(symStart); }
        } else if (++bad >= kBadLimit) {
            Event lo; lo.kind = Event::Lost; lo.far = far; lo.sample = n48; ev.push_back(lo); restartSearch(symStart);
        }
    }

    void run() {
        for (;;) {
            if (st == Search) { search(); if (st == Search) return; }
            else if (st == Fine) { fine(); if (st == Fine) return; }
            else {
                bool more = true;
                while ((int)Y.size() < FS && (more = symbol())) {}
                if ((int)Y.size() < FS) { trim(symStart - 64); return; }
                decodeFrame();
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
