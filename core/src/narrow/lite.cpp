// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// KA-NARROW Lite 2 (KAAL-Lite). See lite.h for the design.
#include "dect2/narrow/lite.h"
#include "dect2/kaalm/ldpc_long.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <map>

namespace dect2::narrow::lite {
namespace detail { int fecKind = 0; }
namespace {

constexpr int PSP = 6, PSH = 2, NPH = PSP / PSH;                   // pilot spacing in carriers; the pattern moves by 2 carriers every symbol (period NPH symbols)
constexpr int N = 90, CP = 25, SYM = 115, NC = 37, DEC = 8;
constexpr int FS = kFrameSymbols;                                  // symbols per frame
constexpr bool isPilotC(int kk, int t) { return ((kk - PSH * (t % NPH)) % PSP + PSP) % PSP == 0; }
constexpr int countPilots() { int n = 0; for (int t = 0; t < FS; t++) for (int k = 0; k < NC; k++) n += isPilotC(k, t); return n; }
constexpr int NP = countPilots();                                  // pilots in a frame
constexpr int NBITS = 2 * (NC * FS - NP);                          // coded bits of a frame
constexpr int FAR_BITS = 224, CLEAR_BITS = 416;                    // info bits (28 and 52 bytes)
constexpr int PERIOD = 24, PREREP = 15, PRE = PERIOD * PREREP;     // preamble: 360 samples at 6 kHz
constexpr int W0 = CP - 3;                                         // the DFT window starts this far into the cyclic prefix
constexpr double kTauC = 12.5, kTauW = 30;                         // the channel is modelled as delays in 12.5 +- 15 samples (apparent delay in the DFT window)
constexpr int NG = 11;                                             // Wiener matrices for 11 noise levels
constexpr double kGam[NG] = {0.003, 0.006, 0.0125, 0.025, 0.05, 0.1, 0.2, 0.4, 0.8, 1.6, 3.2};   // noise over signal per carrier
constexpr int kWin = 4;                                            // the channel at a symbol is estimated from the pilots up to 4 symbols before and after
constexpr double kFd = 2.0;                                        // the fade is modelled with a Doppler spread up to 2 Hz
constexpr int NTAPS_FIR = 129;
constexpr double PI = 3.14159265358979323846;
constexpr double kSnrCal = 0.0;
double tun(const char* n, double d) { const char* e = std::getenv(n); return e ? std::atof(e) : d; }
const double kInitFudge = tun("IF", 1.0), kLlrFudge = tun("LF", 1.0), kDdFudge = tun("DF", 1.0);
const bool kNoTh = tun("NOTH", 0) != 0, kNoTau = tun("NOTAU", 0) != 0, kDbg = tun("DBGD", 0) != 0;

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

// Wiener interpolation: the channel H(k) is modelled as delays uniform in kTauC +- kTauW/2 samples, so H(k+d) H*(k) has the correlation R(d). From a symbol
// with all carriers known (the training symbol) one matrix per noise level gives H on all carriers; the pilots of a frame use wiener2d() below.
struct Wiener {
    std::vector<cf> B[NG];             // NC x NC, from all carriers
    double cB[NG];                     // residual power at the observed carriers over the noise power, when the model is right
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

// 2-D Wiener: H at carrier k of symbol t from observations (symbol offset dt, carrier k); correlation = delay model (frequency) x Bessel (time)
struct Obs { int dt, k; };
inline double j0(double x) { double s = 1, term = 1; for (int m = 1; m < 40; m++) { term *= -(x * x / 4) / ((double)m * m); s += term; } return s; }
inline double rho(int dt) { return j0(2 * PI * kFd * (double)SYM / 6000.0 * std::abs(dt)); }
void wiener2d(const std::vector<Obs>& obs, int t, double gam, std::vector<cf>& M) {
    const int m = (int)obs.size();
    std::vector<cd> Rpp((size_t)m * m), Inv;
    for (int i = 0; i < m; i++) for (int j = 0; j < m; j++)
        Rpp[(size_t)i * m + j] = priorR(obs[(size_t)i].k - obs[(size_t)j].k) * rho(obs[(size_t)i].dt - obs[(size_t)j].dt) + (i == j ? gam : 0.0);
    Inv = Rpp; invert(Inv, m);
    M.assign((size_t)NC * m, cf(0, 0));
    for (int k = 0; k < NC; k++) for (int j = 0; j < m; j++) {
        cd s = 0;
        for (int i = 0; i < m; i++) s += priorR(k - obs[(size_t)i].k) * rho(t - obs[(size_t)i].dt) * Inv[(size_t)i * m + j];
        M[(size_t)k * m + j] = cf((float)s.real(), (float)s.imag());
    }
}

struct Tables {
    std::vector<cf> pre;               // one period of the preamble, unit power
    std::vector<cf> train[2];          // the training symbols with prefix (0 Far, 1 Clear), SYM samples
    std::vector<float> trainX[2];
    std::vector<int> perm;
    std::vector<uint8_t> white;
    uint8_t pilotSign[FS][NC];
    std::vector<cf> tw;                // e^{-j 2 pi k n / N}, [carrier kk][n]
    std::vector<float> fir;
    Wiener wn;
    ConvCode convF{FAR_BITS, 3}, convC{CLEAR_BITS, 2};
    LdpcFec ldpcF{FAR_BITS, 10}, ldpcC{CLEAR_BITS, 18};
    float symAmp;
};

inline bool isPilot(int kk, int t) { return isPilotC(kk, t); }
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
        for (int s = 0; s < FS; s++) for (int j = 0; j < NC; j++) t.pilotSign[s][j] = (uint8_t)((rs.next() >> 11) & 1);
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
        std::vector<int> all;
        for (int k = 0; k < NC; k++) all.push_back(k);
        for (int gi = 0; gi < NG; gi++) wienerFor(all, kGam[gi], t.wn.B[gi], t.wn.cB[gi]);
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
            if (isPilot(kk, t)) X[kk] = cf(T.pilotSign[t][kk] ? 1.f : -1.f, 0);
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
    long symStart = 0; double freq = 0; long fWs0 = 0; double fPh0 = 0;   int bad = 0;
    bool far = true; int frameNo = 0;
    std::vector<std::array<cf, NC>> Y;
    // what the frame is smoothed with from before: the last 3 symbols of the frame before with their pilots (ctxKind 0), or the training symbol in ctxZ[2] (1); the known symbols removed
    std::array<std::array<cf, NC>, 3> ctxZ{}; int ctxKind = 1;
    double sigma2 = 1;                          // noise power per carrier in the DFT output
    static constexpr int PDPN = 45, PDPLO = -8;
    bool pdpInit = false; double pdp[PDPN] = {};   // the power-delay profile, averaged over the frames (apparent delays PDPLO ..)
    std::map<int, std::pair<std::vector<Obs>, std::vector<cf>>> w2;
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

    // Wiener estimate of the channel on all carriers from a symbol with all carriers known (q); returns the noise power per carrier
    static double smoothFull(const std::vector<cf>& q, std::array<cf, NC>& H) {
        const Tables& T = tables();
        double sig = 0; for (const cf& v : q) sig += std::norm(v);
        sig /= NC;
        int gi = 5; double s2 = sig * kGam[gi];
        for (int pass = 0; pass < 3; pass++) {
            const std::vector<cf>& M = T.wn.B[gi];
            for (int k = 0; k < NC; k++) { cf a(0, 0); for (int j = 0; j < NC; j++) a += M[(size_t)k * NC + j] * q[(size_t)j]; H[(size_t)k] = a; }
            double res = 0;
            for (int j = 0; j < NC; j++) res += std::norm(q[(size_t)j] - H[(size_t)j]);
            res /= NC;
            s2 = res / T.wn.cB[gi];
            const double g = s2 / std::max(1e-12, sig - s2);       // noise over signal per carrier
            int ng = 0; while (ng < NG - 1 && kGam[ng] < g * 0.9) ng++;
            if (ng == gi) break;
            gi = ng;
        }
        return std::max(s2, 1e-12);
    }
    // the training symbol is the context of the next frame; it also gives the noise power
    void setTrain(const std::array<cf, NC>& yt, int which, bool first) {
        const Tables& T = tables();
        std::vector<cf> q((size_t)NC);
        for (int k = 0; k < NC; k++) q[(size_t)k] = yt[(size_t)k] * T.trainX[which][(size_t)k];
        std::array<cf, NC> H;
        const double v = smoothFull(q, H) * kInitFudge;
        sigma2 = first ? v : 0.5 * (sigma2 + v);
        ctxZ = {};
        for (int k = 0; k < NC; k++) ctxZ[2][(size_t)k] = q[(size_t)k];
        ctxKind = 1;
    }
    // observations used for symbol t, and the matrix that turns them into H on all carriers
    const std::pair<std::vector<Obs>, std::vector<cf>>& entry(int t, int gi) {
        const int key = (ctxKind * FS + t) * NG + gi;
        auto it = w2.find(key);
        if (it != w2.end()) return it->second;
        std::vector<Obs> obs;
        if (ctxKind == 0) { for (int dt = -3; dt <= -1; dt++) if (t - dt <= kWin) for (int k = 0; k < NC; k++) if (isPilot(k, dt + FS)) obs.push_back({dt, k}); }
        else if (t + 1 <= kWin) for (int k = 0; k < NC; k++) obs.push_back({-1, k});
        for (int dt = std::max(0, t - kWin); dt <= std::min(FS - 1, t + kWin); dt++) for (int k = 0; k < NC; k++) if (isPilot(k, dt)) obs.push_back({dt, k});
        std::vector<cf> M;
        wiener2d(obs, t, kGam[gi], M);
        return w2.emplace(key, std::make_pair(std::move(obs), std::move(M))).first->second;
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
        setTrain(yt, which, true);
        freq = f0; symStart = bestS + SYM; bad = 0; frameNo = 0; pdpInit = false; Y.clear(); syncDone = false;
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
            setTrain(yt, far ? 0 : 1, false);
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
        std::vector<std::array<cf, NC>> Z((size_t)FS);                   // the pilots with their known values removed
        for (int t = 0; t < FS; t++) for (int kk = 0; kk < NC; kk++) Z[(size_t)t][(size_t)kk] = isPilot(kk, t) ? Y[(size_t)t][(size_t)kk] * (T.pilotSign[t][kk] ? 1.f : -1.f) : cf(0, 0);
        // phase turn per symbol (carrier offset left over): pilots 3 symbols apart sit on the same carriers
        cd acc = 0; double pw = 0; int np = 0;
        for (int t = 0; t < FS; t++) for (int kk = 0; kk < NC; kk++) if (isPilot(kk, t)) {
            pw += std::norm(Z[(size_t)t][(size_t)kk]); np++;
            if (t + NPH < FS) acc += cd(Z[(size_t)(t + NPH)][(size_t)kk].real(), Z[(size_t)(t + NPH)][(size_t)kk].imag()) * std::conj(cd(Z[(size_t)t][(size_t)kk].real(), Z[(size_t)t][(size_t)kk].imag()));
        }
        pw /= np;
        const double th = kNoTh ? 0.0 : std::atan2(acc.imag(), acc.real()) / NPH;
        const double g = sigma2 / std::max(pw - sigma2, 0.03 * sigma2);
        int gi = 0; for (int i = 1; i < NG; i++) if (std::fabs(std::log(kGam[i] / g)) < std::fabs(std::log(kGam[gi] / g))) gi = i;
        std::vector<std::array<cf, NC>> H((size_t)FS);
        for (int t = 0; t < FS; t++) {
            const auto& e = entry(t, gi);
            const int m = (int)e.first.size();
            std::vector<cf> zr((size_t)m);
            for (int j = 0; j < m; j++) { const Obs& o = e.first[(size_t)j]; const cf z = o.dt < 0 ? ctxZ[(size_t)(o.dt + 3)][(size_t)o.k] : Z[(size_t)o.dt][(size_t)o.k]; zr[(size_t)j] = z * cis(th * (t - o.dt)); }
            for (int k = 0; k < NC; k++) { cf a(0, 0); for (int j = 0; j < m; j++) a += e.second[(size_t)k * m + j] * zr[(size_t)j]; H[(size_t)t][(size_t)k] = a; }
        }
        double sig = 0;
        std::vector<float> llr((size_t)NBITS);
        const double kl = 2.8284271 / (sigma2 * kLlrFudge);
        int bitAt = 0;
        for (int t = 0; t < FS; t++) for (int kk = 0; kk < NC; kk++) {
            sig += std::norm(H[(size_t)t][(size_t)kk]);
            if (isPilot(kk, t)) continue;
            const cf p = Y[(size_t)t][(size_t)kk] * std::conj(H[(size_t)t][(size_t)kk]);
            const size_t b = (size_t)bitAt * 2; bitAt++;
            llr[b] = (float)std::clamp(kl * p.real(), -30.0, 30.0);
            llr[b + 1] = (float)std::clamp(kl * p.imag(), -30.0, 30.0);
        }
        std::vector<float> sentL((size_t)NBITS);
        for (int i = 0; i < NBITS; i++) sentL[(size_t)T.perm[(size_t)i]] = llr[(size_t)i];
        const int L = far ? FAR_BITS : CLEAR_BITS;
        std::vector<uint8_t> u((size_t)L);
        fecDecode(far, sentL.data(), u.data());
        std::vector<uint8_t> info((size_t)L / 8, 0);
        for (int i = 0; i < L; i++) { const uint8_t bb = u[(size_t)i] ^ T.white[(size_t)i]; info[(size_t)i / 8] |= (uint8_t)(bb << (7 - i % 8)); }
        Event e; e.kind = Event::Frame; e.far = far; e.offsetHz = freq; e.sample = n48;
        e.ok = unpackFrame(info, e.f);
        if (e.ok) e.f.far = far;
        // the noise power: from the frame itself when it passed (the sent symbols are known), else it can only grow
        {
            std::vector<uint8_t> sent((size_t)NBITS);
            fecEncode(far, u.data(), sent.data());
            const float r2 = 0.70710678f;
            double errOk = 0, errHd = 0; int cnt = 0;
            bitAt = 0;
            for (int t = 0; t < FS; t++) for (int kk = 0; kk < NC; kk++) {
                if (isPilot(kk, t)) continue;
                const size_t b = (size_t)bitAt * 2; bitAt++;
                const cf Hh = H[(size_t)t][(size_t)kk], Yv = Y[(size_t)t][(size_t)kk];
                const cf X((1.f - 2.f * sent[(size_t)T.perm[b]]) * r2, (1.f - 2.f * sent[(size_t)T.perm[b + 1]]) * r2);
                const cf p = Yv * std::conj(Hh);
                const cf Xh((p.real() >= 0 ? 1.f : -1.f) * r2, (p.imag() >= 0 ? 1.f : -1.f) * r2);
                errOk += std::norm(Yv - Hh * X); errHd += std::norm(Yv - Hh * Xh); cnt++;
            }
            if (e.ok) sigma2 = 0.6 * sigma2 + 0.4 * (errOk / cnt) * kDdFudge;
            else if (errHd / cnt > sigma2) sigma2 = 0.7 * sigma2 + 0.3 * (errHd / cnt);
        }
        e.snrDb = (float)(10 * std::log10(std::max(1e-9, sig / (FS * NC) / sigma2)) + kSnrCal);
        if (kDbg) fprintf(stderr, "fr %d s2 %.4g P %.3g th %.3f g %.3g gi %d ok %d freq %.2f\n", frameNo, sigma2, sig / (FS * NC), th, g, gi, (int)e.ok, freq);
        // follow the carrier and the clock (a lost frame, a fade, gives no trustworthy estimate)
        const double dTheta = e.ok ? 0.5 * th : 0.0;
        long next = symStart + (long)FS * SYM;
        int shiftNow = 0;
        if (e.ok) {
            double pn[PDPN] = {}, tot = 0;
            for (int s0 = 0; s0 + NPH <= FS; s0 += NPH) {
                std::vector<cf> zz; std::vector<int> kk;
                for (int k = 0; k < NC; k += PSH) for (int t = s0; t < s0 + NPH; t++) if (isPilot(k, t)) { zz.push_back(Z[(size_t)t][(size_t)k] * cis(th * (s0 + 1 - t))); kk.push_back(k); }
                for (int i = 0; i < PDPN; i++) {
                    cd a = 0;
                    for (size_t j = 0; j < zz.size(); j++) { const double ph = 2 * PI * kOf(kk[j]) * (PDPLO + i) / N; a += cd(zz[j].real(), zz[j].imag()) * cd(std::cos(ph), std::sin(ph)); }
                    pn[i] += std::norm(a);
                }
            }
            for (double v : pn) tot += v;
            for (int i = 0; i < PDPN; i++) { pn[i] /= std::max(tot, 1e-30); pdp[i] = pdpInit ? 0.85 * pdp[i] + 0.15 * pn[i] : pn[i]; }
            pdpInit = true;
            double pm = 0; for (double v : pdp) pm = std::max(pm, v);
            int first = -1, last = -1;
            for (int i = 0; i < PDPN; i++) if (pdp[i] > 0.12 * pm) { if (first < 0) first = i; last = i; }
            const double mid = PDPLO + 0.5 * (first + last);
            if (kNoTau) {} else if (mid - kTauC > 3.0) { shiftNow = 1; for (int i = 0; i + 1 < PDPN; i++) pdp[i] = pdp[i + 1]; pdp[PDPN - 1] = 0; }
            else if (mid - kTauC < -3.0) { shiftNow = -1; for (int i = PDPN - 1; i > 0; i--) pdp[i] = pdp[i - 1]; pdp[0] = 0; }
        }
        next += shiftNow;
        fPh0 += 2 * PI * freq * (double)(next - fWs0) / 6000.0; fWs0 = next;
        freq += dTheta / (2 * PI * SYM / 6000.0);
        // the pilots of the last symbols are the context of the next frame, as seen from the next window position (a window later by d turns every delay down by d)
        for (int i = 0; i < 3; i++) for (int k = 0; k < NC; k++) ctxZ[(size_t)i][(size_t)k] = Z[(size_t)(FS - 3 + i)][(size_t)k] * (shiftNow ? cis(2 * PI * kOf(k) * shiftNow / N) : cf(1, 0));
        ctxKind = 0;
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
