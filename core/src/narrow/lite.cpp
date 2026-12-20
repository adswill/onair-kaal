// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// KA-NARROW Lite 2 (KAAL-Lite). See lite.h for the design.
#include "dect2/narrow/lite.h"
#include "dect2/kaalm/ldpc_long.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <cstdio>
#include <cstdlib>

namespace dect2::narrow::lite {
namespace detail { int fecKind = 0; }
static std::vector<std::vector<uint8_t>> g_dbgTx;
namespace {

constexpr int PSP = 8;                                             // pilot spacing in carriers
constexpr int N = 96, CP = 19, SYM = 115, NC = 39, NP = 5, ND = NC - NP, DEC = 8;
constexpr int FS = kFrameSymbols;                                  // symbols per frame
constexpr int NBITS = 2 * ND * FS;                                 // coded bits of a frame: 544
constexpr int FAR_BITS = 224, CLEAR_BITS = 416;                    // info bits (28 and 52 bytes)
constexpr int PERIOD = 24, PREREP = 15, PRE = PERIOD * PREREP;     // preamble: 360 samples at 6 kHz
constexpr int W0 = CP - 3;                                         // the DFT window starts this far into the cyclic prefix
constexpr int NT = 14, TAU0 = -14, TAUSTEP = 2;                    // channel taps at -14, -12 .. +12 samples
constexpr int NTAPS_FIR = 129;
constexpr double PI = 3.14159265358979323846;
constexpr int HW = 8;                                              // channel smoothing: triangle over +-HW symbols (not into the future of the frame)
constexpr double kLambda = 5;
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

struct Tables {
    std::vector<cf> pre;               // one period of the preamble, unit power
    std::vector<cf> train[2];          // the training symbols with prefix (0 Far, 1 Clear), SYM samples
    std::vector<float> trainX[2];
    std::vector<int> perm;
    std::vector<uint8_t> white;
    uint8_t pilotSign[FS][NP];
    std::vector<cf> tw;                // e^{-j 2 pi k n / N}, [carrier kk][n]
    std::vector<float> fir;
    cf W[2][NT][2 * NP];               // LS channel taps from the pilots of this symbol (cur set s) and the previous one, per s
    cf B[NC][NT];
    ConvCode convF{FAR_BITS, 3}, convC{CLEAR_BITS, 2};
    LdpcFec ldpcF{FAR_BITS, 10}, ldpcC{CLEAR_BITS, 18};
    float symAmp;
};

inline int setOf(int t) { return ((t % 2) + 2) % 2; }
inline int pilotOffset(int set) { return set ? 6 : 2; }
inline int pilotCarrier(int j, int set) { return pilotOffset(set) + PSP * j; }
inline bool isPilot(int kk, int t) { return kk % PSP == pilotOffset(setOf(t)); }
inline double kOf(int kk) { return kk - 19; }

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
        for (int s = 0; s < FS; s++) for (int j = 0; j < NP; j++) t.pilotSign[s][j] = (uint8_t)((rs.next() >> 11) & 1);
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
        for (int set = 0; set < 2; set++) {
            cd A[2 * NP][NT];
            for (int j = 0; j < 2 * NP; j++) for (int m = 0; m < NT; m++) {
                const int car = j < NP ? pilotCarrier(j, set) : pilotCarrier(j - NP, 1 - set);
                const double ph = -2 * PI * kOf(car) * (TAU0 + TAUSTEP * m) / N;
                A[j][m] = cd(std::cos(ph), std::sin(ph));
            }
            cd G[NT][2 * NT];
            for (int a = 0; a < NT; a++) for (int b = 0; b < NT; b++) {
                cd s = 0; for (int j = 0; j < 2 * NP; j++) s += std::conj(A[j][a]) * A[j][b];
                G[a][b] = s + (a == b ? kLambda : 0.0); G[a][NT + b] = a == b ? 1.0 : 0.0;
            }
            for (int c = 0; c < NT; c++) {
                int pv = c; for (int r2 = c + 1; r2 < NT; r2++) if (std::abs(G[r2][c]) > std::abs(G[pv][c])) pv = r2;
                for (int k = 0; k < 2 * NT; k++) std::swap(G[c][k], G[pv][k]);
                const cd d = G[c][c];
                for (int k = 0; k < 2 * NT; k++) G[c][k] /= d;
                for (int r2 = 0; r2 < NT; r2++) if (r2 != c) { const cd f = G[r2][c]; for (int k = 0; k < 2 * NT; k++) G[r2][k] -= f * G[c][k]; }
            }
            for (int m = 0; m < NT; m++) for (int j = 0; j < 2 * NP; j++) {
                cd s = 0; for (int a = 0; a < NT; a++) s += G[m][NT + a] * std::conj(A[j][a]);
                t.W[set][m][j] = cf((float)s.real(), (float)s.imag());
            }
        }
        for (int kk = 0; kk < NC; kk++) for (int m = 0; m < NT; m++) { const double ph = -2 * PI * kOf(kk) * (TAU0 + TAUSTEP * m) / N; t.B[kk][m] = cf((float)std::cos(ph), (float)std::sin(ph)); }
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
    p_->frames = 0; p_->far = far; g_dbgTx.clear();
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
    p_->frames++; g_dbgTx.push_back(tx);
    const float r2 = 0.70710678f;
    for (int t = 0; t < FS; t++) {
        cf X[NC];
        int d = 0;
        for (int kk = 0; kk < NC; kk++) {
            if (isPilot(kk, t)) X[kk] = cf(T.pilotSign[t][kk / PSP] ? 1.f : -1.f, 0);
            else {
                const size_t b = (size_t)(t * ND + d) * 2; d++;
                X[kk] = cf((1.f - 2.f * tx[b]) * r2, (1.f - 2.f * tx[b + 1]) * r2);
            }
        }
        symbolTime(T.symAmp, nullptr, X, sym);
        x.insert(x.end(), sym.begin(), sym.end());
    }
    return p_->up(x);
}

// ---------------------------------------------------------------- receiver
namespace {
struct Entry { cf v[NP]; cf alt[NP]; bool hasAlt = false; };   // pilot carriers of a symbol times their known signs; alt: the other set (training symbol)
}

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
    long symStart = 0; double freq = 0; long fWs0 = 0; double fPh0 = 0;   int bad = 0; double tauAvg = 0, tauRef = 0; bool tauInit = false;
    bool far = true; int frameNo = 0;
    std::vector<std::array<cf, NC>> Y;
    std::vector<Entry> cur;
    std::deque<Entry> hist;
    uint64_t lastSnrDummy = 0;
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
    void restartSearch(long from) { st = Search; t0 = from; tpos = from; resetDet(); Y.clear(); cur.clear(); hist.clear(); }

    // DFT of the symbol that starts at s (prefix included), derotated by f
    void dft(long s, double f, std::array<cf, NC>& y) const {
        const Tables& T = tables();
        std::vector<cf> z((size_t)N);
        const long ws = s + W0;
        cd rot = std::polar(1.0, -(fPh0 + 2 * PI * f * (double)(ws - fWs0) / 6000.0)); const cd step = std::polar(1.0, -2 * PI * f / 6000.0);
        for (int n = 0; n < N; n++) { const cf v = at(ws + n); z[(size_t)n] = cf((float)(v.real() * rot.real() - v.imag() * rot.imag()), (float)(v.real() * rot.imag() + v.imag() * rot.real())); rot *= step; }
        for (int kk = 0; kk < NC; kk++) { cf a(0, 0); const cf* w = &T.tw[(size_t)kk * N]; for (int n = 0; n < N; n++) a += z[(size_t)n] * w[n]; y[(size_t)kk] = a; }
    }
    Entry trainEntry(const std::array<cf, NC>& y, int which) const {
        const Tables& T = tables();
        Entry e; e.hasAlt = true;
        for (int j = 0; j < NP; j++) { e.v[j] = y[(size_t)pilotCarrier(j, 1)] * T.trainX[which][(size_t)pilotCarrier(j, 1)]; e.alt[j] = y[(size_t)pilotCarrier(j, 0)] * T.trainX[which][(size_t)pilotCarrier(j, 0)]; }
        return e;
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
        // centre the window on the delay profile of the training symbol (all carriers known)
        long shift = 0;
        {
            std::array<cf, NC> yk; dft(bestS, f0, yk);
            std::array<cd, NC> Hk{};
            for (int kk = 0; kk < NC; kk++) Hk[(size_t)kk] = cd(yk[(size_t)kk].real(), yk[(size_t)kk].imag()) * (double)T.trainX[which][(size_t)kk];
            double sw = 0, sc = 0, pmax = 0; std::array<double, 33> pw{};
            for (int tau = -16; tau <= 16; tau++) {
                cd a = 0; for (int kk = 0; kk < NC; kk++) { const double ph = 2 * PI * kOf(kk) * tau / N; a += Hk[(size_t)kk] * cd(std::cos(ph), std::sin(ph)); }
                pw[(size_t)(tau + 16)] = std::norm(a); pmax = std::max(pmax, pw[(size_t)(tau + 16)]);
            }
            for (int tau = -16; tau <= 16; tau++) if (pw[(size_t)(tau + 16)] > 0.15 * pmax) { sw += pw[(size_t)(tau + 16)]; sc += pw[(size_t)(tau + 16)] * tau; }
            if (sw > 0) shift = std::lround(sc / sw - (TAU0 + TAUSTEP * (NT - 1) / 2.0));
            shift = std::clamp<long>(shift, -12, 12);
        }
        if (getenv("LITE_DBG5")) fprintf(stderr, "fine: bestS-1110 = %ld shift %ld f0 %.2f C %.3f longPre %d fEst %.2f\n", bestS - 1110, shift, f0, bestC, (int)longPre, fEst);
        bestS += shift;
        fWs0 = 0; fPh0 = 0;
        std::array<cf, NC> yt; dft(bestS, f0, yt);
        far = which == 0;
        hist.clear(); hist.push_back(trainEntry(yt, which));
        freq = f0; symStart = bestS + SYM; bad = 0; frameNo = 0; tauInit = false; tauAvg = 0; Y.clear(); cur.clear();
        Event e; e.kind = Event::Start; e.far = far; e.offsetHz = freq; e.sample = n48; ev.push_back(e);
        st = Track;
    }

    // the next symbol of the frame being collected
    bool symbol() {
        const Tables& T = tables();
        if (Y.empty() && frameNo > 0 && frameNo % kFramesPerSync == 0 && !syncDone) {
            // the sync pair: skip the periodic symbol, take the training symbol as a channel sample
            if (avail() < symStart + 2 * SYM + W0 + N + 4) return false;
            std::array<cf, NC> yt; dft(symStart + SYM, freq, yt);
            hist.clear(); hist.push_back(trainEntry(yt, far ? 0 : 1));
            symStart += 2 * SYM; syncDone = true;
        }
        const int t = (int)Y.size();
        const long s = symStart + (long)t * SYM;
        if (avail() < s + W0 + N + 2) return false;
        std::array<cf, NC> y; dft(s, freq, y);
        Y.push_back(y);
        Entry e;
        for (int j = 0; j < NP; j++) e.v[j] = y[(size_t)pilotCarrier(j, setOf(t))] * (T.pilotSign[t][j] ? 1.f : -1.f);
        cur.push_back(e);
        return true;
    }
    bool syncDone = false;

    void decodeFrame() {
        const Tables& T = tables();
        const int h = (int)hist.size();
        std::vector<const Entry*> E;
        for (auto& e : hist) E.push_back(&e);
        for (auto& e : cur) E.push_back(&e);
        const int total = (int)E.size();
        auto lt = [&](int i) { return i - h; };
        cd acc = 0;
        for (int i = 2; i < total; i++) for (int j = 0; j < NP; j++) { const cf a = E[(size_t)i]->v[j], b = E[(size_t)i - 2]->v[j]; acc += cd(a.real(), a.imag()) * std::conj(cd(b.real(), b.imag())); }
        const double theta = std::abs(acc) > 1e-9 ? std::atan2(acc.imag(), acc.real()) / 2 : 0.0;
        // taps per entry (valid from the second, or the first when it carries both sets)
        std::vector<std::array<cf, NT>> c((size_t)total);
        std::vector<bool> ok((size_t)total, false);
        for (int i = 0; i < total; i++) {
            const Entry& e = *E[(size_t)i];
            cf vv[2 * NP];
            const cf rot = cis(-theta * lt(i));
            for (int j = 0; j < NP; j++) vv[j] = e.v[j] * rot;
            if (e.hasAlt) for (int j = 0; j < NP; j++) vv[NP + j] = e.alt[j] * rot;
            else if (i > 0) { const cf rp2 = cis(-theta * lt(i - 1)); for (int j = 0; j < NP; j++) vv[NP + j] = E[(size_t)i - 1]->v[j] * rp2; }
            else continue;
            const int set = setOf(lt(i));
            for (int m = 0; m < NT; m++) { cf a(0, 0); for (int j = 0; j < 2 * NP; j++) a += T.W[set][m][j] * vv[j]; c[(size_t)i][(size_t)m] = a; }
            ok[(size_t)i] = true;
        }
        double res = 0, sig = 0, cen = 0, cenw = 0;
        std::vector<std::array<cf, NC>> H((size_t)FS);
        for (int t = 0; t < FS; t++) {
            std::array<cf, NT> cs{};
            float ws = 0;
            for (int u = -HW; u <= HW; u++) {
                const int q = h + t + u;
                if (q < 0 || q > h + FS - 1 || !ok[(size_t)q]) continue;
                const float w = (float)(HW + 1 - std::abs(u));
                for (int m = 0; m < NT; m++) cs[(size_t)m] += c[(size_t)q][(size_t)m] * w;
                ws += w;
            }
            if (ws > 0) for (auto& v : cs) v /= ws;
            for (int kk = 0; kk < NC; kk++) { cf a(0, 0); for (int m = 0; m < NT; m++) a += T.B[kk][m] * cs[(size_t)m]; H[(size_t)t][(size_t)kk] = a; sig += std::norm(a); }
            const cf rot = cis(-theta * t);
            if (getenv("LITE_DBG2") && frameNo == 3 && t < 3) for (int j = 0; j < NP; j++) { const cf vv = cur[(size_t)t].v[j] * rot, hh = H[(size_t)t][(size_t)pilotCarrier(j, setOf(t))]; fprintf(stderr, "t%d j%d v %.2f@%.2f H %.2f@%.2f\n", t, j, std::abs(vv), std::arg(vv), std::abs(hh), std::arg(hh)); }
            for (int j = 0; j < NP; j++) res += std::norm(cur[(size_t)t].v[j] * rot - H[(size_t)t][(size_t)pilotCarrier(j, setOf(t))]);
            for (int m = 0; m < NT; m++) { const double e = std::norm(cs[(size_t)m]); cen += e * (TAU0 + TAUSTEP * m); cenw += e; }
        }
        const double sigma2 = res / (FS * NP) * kSigmaFudge + 1e-9;
        const double sigPow = sig / (FS * NC);
        const double snrDb = 10 * std::log10(std::max(1e-9, sigPow / sigma2)) + kSnrCal;
        if (getenv("LITE_DBG")) fprintf(stderr, "frame %d sigPow %.4g res/pilot %.4g theta %.4f h %d\n", frameNo, sigPow, res / (FS * NP), theta, h);
        std::vector<float> llr((size_t)NBITS);
        double dbgE = 0; int dbgN = 0;
        for (int t = 0; t < FS; t++) {
            int d = 0;
            const cf rot = cis(-theta * t);
            for (int kk = 0; kk < NC; kk++) {
                if (isPilot(kk, t)) continue;
                const cf p = Y[(size_t)t][(size_t)kk] * rot * std::conj(H[(size_t)t][(size_t)kk]);
                if (getenv("LITE_DBG3")) { const double h2 = std::norm(H[(size_t)t][(size_t)kk]); const cf q = p / (float)h2; const cf hd(q.real() > 0 ? 0.7071f : -0.7071f, q.imag() > 0 ? 0.7071f : -0.7071f); dbgE += std::norm(q / std::abs(q) - hd / std::abs(hd)); dbgN++; }
                const double k = 2.8284271 / sigma2;
                const size_t b = (size_t)(t * ND + d) * 2; d++;
                llr[b] = (float)std::clamp(k * p.real(), -30.0, 30.0);
                llr[b + 1] = (float)std::clamp(k * p.imag(), -30.0, 30.0);
            }
        }
        if (getenv("LITE_DBG3") && frameNo == 3) fprintf(stderr, "evm noise var per symbol %.4f (dB %.2f)\n", dbgE / dbgN, 10 * log10(1.0 / (dbgE / dbgN)));
        if (getenv("LITE_DBG4") && frameNo < (int)g_dbgTx.size()) { int be = 0; for (int i = 0; i < NBITS; i++) be += ((llr[(size_t)i] < 0) != (g_dbgTx[(size_t)frameNo][(size_t)i] != 0)); fprintf(stderr, "frame %d coded bit errors %d / %d (%.3f) | per symbol:", frameNo, be, NBITS, be / (double)NBITS); for (int t2 = 0; t2 < FS; t2++) { int e2 = 0; for (int i = t2 * 2 * ND; i < (t2 + 1) * 2 * ND; i++) e2 += ((llr[(size_t)i] < 0) != (g_dbgTx[(size_t)frameNo][(size_t)i] != 0)); fprintf(stderr, " %d", e2); } fprintf(stderr, "\n"); }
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
        // follow the carrier and the clock, also when this frame was lost
        const double dTheta = 0.6 * theta;
        const double centroid = cenw > 0 ? cen / cenw : 0.0;
        if (!tauInit) { tauAvg = tauRef = centroid; tauInit = true; } else tauAvg = 0.6 * tauAvg + 0.4 * centroid;
        long next = symStart + (long)FS * SYM;
        if (getenv("LITE_NOTAU")) {} else if (tauAvg - tauRef > 1.5) { next++; tauAvg -= 1; } else if (tauAvg - tauRef < -1.5) { next--; tauAvg += 1; }
        fPh0 += 2 * PI * freq * (double)(next - fWs0) / 6000.0; fWs0 = next;
        freq += dTheta / (2 * PI * SYM / 6000.0);
        for (int i = 0; i < total; i++) { const cf r2 = cis(dTheta * (FS - lt(i))); Entry& en = i < h ? hist[(size_t)i] : cur[(size_t)(i - h)]; for (int j = 0; j < NP; j++) { en.v[j] *= r2; en.alt[j] *= r2; } }
        symStart = next;
        for (auto& x : cur) hist.push_back(x);
        while ((int)hist.size() > HW + 1) hist.pop_front();
        cur.clear(); Y.clear();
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
