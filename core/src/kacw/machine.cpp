// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KACW Machine: 4-FSK bursts, tone spacing = baud, symbol time = Morse unit / 3.
//   frame = 24 sync symbols (4 words, one per length class) + K=7 rate 1/2 coded (callsign, text, CRC-16, tail), symbol-interleaved.
//   receiver: decimate, spectrogram (power-of-two FFT, hop 1/8 symbol), sync search over every base pitch and class, then a fine
//   search of time and pitch on the raw samples, noncoherent soft decisions (Rician), Viterbi, CRC.
#include "dect2/kacw/kacw.h"
#include "internal.h"
#include <algorithm>
#include <deque>
#include <numeric>

namespace dect2::kacw {
using namespace detail;

namespace {
const std::string kAlpha = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 .,?/=-";   // 43 characters, 6 bits each
int codeOf(char c) { const size_t p = kAlpha.find(c); return p == std::string::npos ? 36 : (int)p; }
char charOf(int v) { return v >= 0 && v < (int)kAlpha.size() ? kAlpha[v] : ' '; }

int classOf(size_t n) { for (int i = 0; i < 4; i++) if ((int)n <= kClassChars[i]) return i; return 3; }
int payloadSymbols(int cls) { return 58 + 6 * kClassChars[cls]; }   // 36 + 6 N + 16 + 6 bits, rate 1/2, 2 bits a symbol

// four sync words: searched once, deterministic. Low autocorrelation sidelobes and low cross-correlation at every shift.
struct SyncWords {
    uint8_t w[4][kSyncSymbols];
    SyncWords() {
        uint64_t s = 0x9E3779B97F4A7C15ull;
        auto rnd = [&]() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s; };
        int best = 1 << 30;
        for (int it = 0; it < 4000; it++) {
            uint8_t c[4][kSyncSymbols];
            for (auto& r : c) for (auto& v : r) v = (uint8_t)(rnd() & 3);
            int worst = 0;
            for (int a = 0; a < 4; a++)
                for (int b = a; b < 4; b++)
                    for (int sh = -(kSyncSymbols - 1); sh < kSyncSymbols; sh++) {
                        if (a == b && sh == 0) continue;
                        int m = 0, ov = 0;
                        for (int i = 0; i < kSyncSymbols; i++) { const int j = i + sh; if (j < 0 || j >= kSyncSymbols) continue; ov++; m += c[a][i] == c[b][j]; }
                        worst = std::max(worst, m * 24 / std::max(ov, 1) + (ov < 12 ? 0 : 0));
                    }
            if (worst < best) { best = worst; std::copy(&c[0][0], &c[0][0] + 4 * kSyncSymbols, &w[0][0]); }
        }
    }
};
const SyncWords& sync() { static const SyncWords s; return s; }

const int kGray[4] = {0, 1, 3, 2};   // 2 bits -> tone
const int kUngray[4] = {0, 1, 3, 2};

int parity(unsigned v) { return __builtin_parity(v); }

std::vector<uint8_t> convEncode(const std::vector<uint8_t>& bits) {   // K=7, 133 and 171 octal
    std::vector<uint8_t> o; o.reserve(bits.size() * 2);
    unsigned s = 0;
    for (uint8_t u : bits) {
        const unsigned reg = ((unsigned)u << 6) | s;
        o.push_back((uint8_t)parity(reg & 0133)); o.push_back((uint8_t)parity(reg & 0171));
        s = reg >> 1;
    }
    return o;
}

// llr[i] > 0 favours a 1. Returns the information bits (the encoder ended in state 0).
std::vector<uint8_t> viterbi(const std::vector<float>& llr) {
    const size_t n = llr.size() / 2;
    std::vector<float> pm(64, -1e30f), nm(64);
    pm[0] = 0;
    std::vector<uint8_t> dec(n * 64);
    for (size_t t = 0; t < n; t++) {
        std::fill(nm.begin(), nm.end(), -1e30f);
        const float l0 = llr[2 * t], l1 = llr[2 * t + 1];
        for (unsigned s = 0; s < 64; s++) {
            if (pm[s] < -1e29f) continue;
            for (unsigned u = 0; u < 2; u++) {
                const unsigned reg = (u << 6) | s, ns = reg >> 1;
                const float bm = (parity(reg & 0133) ? l0 : -l0) + (parity(reg & 0171) ? l1 : -l1);
                const float m = pm[s] + bm;
                if (m > nm[ns]) { nm[ns] = m; dec[t * 64 + ns] = (uint8_t)(s & 1); }   // the bit that falls out of the register
            }
        }
        pm.swap(nm);
    }
    std::vector<uint8_t> bits(n);
    unsigned s = 0;
    for (size_t t = n; t-- > 0;) {
        const unsigned u = s >> 5, low = dec[t * 64 + s];
        bits[t] = (uint8_t)u;
        s = ((s << 1) & 63) | low;
    }
    return bits;
}

int stride(int n) { int s = (int)std::sqrt((double)n); for (;; s++) if (std::gcd(s, n) == 1) return s; }

std::vector<uint8_t> frameInfoBits(const std::string& callsign, const std::string& text, int cls) {
    const int N = kClassChars[cls];
    std::string cs = cleanText(callsign), tx = cleanText(text);
    cs.resize(kCallChars, ' ');
    tx.resize(N, ' ');
    std::vector<uint8_t> bytes;
    for (char c : cs) bytes.push_back((uint8_t)codeOf(c));
    for (char c : tx) bytes.push_back((uint8_t)codeOf(c));
    const uint16_t crc = crc16(bytes.data(), bytes.size());
    std::vector<uint8_t> bits;
    for (uint8_t b : bytes) for (int i = 5; i >= 0; i--) bits.push_back((b >> i) & 1);
    for (int i = 15; i >= 0; i--) bits.push_back((crc >> i) & 1);
    for (int i = 0; i < 6; i++) bits.push_back(0);
    return bits;
}
}  // namespace

MachineTiming machineTiming(double wpm, double spu) {
    MachineTiming t;
    t.symbolSec = 1.2 / wpm / spu;
    t.baud = 1.0 / t.symbolSec;
    t.spacingHz = t.baud;
    t.widthHz = 5 * t.baud;   // four tones and the main lobe of the outer two
    double bestErr = 1e9;
    for (int d = 6; d <= 12; d++) {
        const double h = t.symbolSec * kFs / d / 8;
        const double err = std::abs(h - std::round(h)) / h + 1e-6 * std::abs(d - 8);
        if (err < bestErr) { bestErr = err; t.decim = d; }
    }
    t.tsP = (int)std::lround(t.symbolSec * kFs / t.decim);
    return t;
}

std::vector<uint8_t> machineSymbols(const std::string& callsign, const std::string& text) {
    const int cls = classOf(cleanText(text).size());
    const auto bits = frameInfoBits(callsign, text, cls);
    const auto coded = convEncode(bits);
    const int np = payloadSymbols(cls);
    std::vector<uint8_t> c(np);
    for (int i = 0; i < np; i++) c[i] = (uint8_t)(kGray[(coded[2 * i] << 1) | coded[2 * i + 1]]);
    std::vector<uint8_t> out(sync().w[cls], sync().w[cls] + kSyncSymbols);
    const int st = stride(np);
    for (int j = 0; j < np; j++) out.push_back(c[(size_t)j * st % np]);
    return out;
}

double machineSeconds(const std::string& text, const MachineParams& p) {
    const int cls = classOf(cleanText(text).size());
    return (kSyncSymbols + payloadSymbols(cls)) * machineTiming(p.wpm, p.symbolsPerUnit).symbolSec;
}

std::vector<cf> modulateMachine(const std::string& callsign, const std::string& text, const MachineParams& p) {
    const MachineTiming T = machineTiming(p.wpm, p.symbolsPerUnit);
    const std::string s = cleanText(text);
    std::vector<cf> y;
    const int guard = (int)std::lround(3 * T.symbolSec * kFs);
    const int ramp = (int)std::lround(std::min(0.004, T.symbolSec / 3) * kFs);
    size_t pos = 0;
    do {
        const std::string part = s.substr(pos, kClassChars[3]);
        pos += kClassChars[3];
        const auto sy = machineSymbols(callsign, part);
        const size_t start = y.size();
        long total = (long)std::llround(sy.size() * T.symbolSec * kFs);
        y.resize(start + total);
        double ph = 0;
        size_t idx = 0;
        for (size_t k = 0; k < sy.size(); k++) {
            const long a = (long)std::llround(k * T.symbolSec * kFs), b = (long)std::llround((k + 1) * T.symbolSec * kFs);
            const double w = 2 * kPi * (p.baseHz + sy[k] * T.spacingHz) / kFs;
            for (long i = a; i < b; i++) {
                double amp = 1;
                if (i < ramp) amp = 0.5 - 0.5 * std::cos(kPi * (double)i / ramp);
                else if (total - 1 - i < ramp) amp = 0.5 - 0.5 * std::cos(kPi * (double)(total - 1 - i) / ramp);
                y[start + i] = cf((float)(amp * std::cos(ph)), (float)(amp * std::sin(ph)));
                ph += w;
            }
            idx = k;
        }
        (void)idx;
        if (pos < s.size()) y.resize(y.size() + guard, cf(0, 0));
    } while (pos < s.size());
    return y;
}

// ---- receiver ----
namespace {
struct Lock { long start; double baseHz; int cls; long endNeeded; };
}

struct MachineRx::Impl {
    MachineParams P;
    MachineTiming T;
    double tsF, fsd, binHz;
    int tsI, hop, N, nb, bin0, rowsPerSym;
    std::vector<float> taps;
    std::vector<cf> in, dec;
    long decBase = 0;      // absolute index of dec[0]
    long decCount = 0;     // decimated samples so far
    size_t inPos = 0;
    Fft fft{256};
    std::vector<float> frac;           // ring rows: nb * 4
    long nextRow = 0;
    static constexpr int kRowRing = 512;
    static constexpr double kSyncMargin = 0.03;
    std::vector<int> kb;               // tone bin for base b, tone k
    long bestRow = -1; double bestM = 0; int bestBin = 0, bestCls = 0; int since = 0;
    long lastLockRow = -100000; int lastLockBin = 0;
    std::deque<Lock> pending;
    std::vector<MachineFrame> done;
    int nlocks = 0;
    double thr = 0.36;                 // sync threshold: never below this, raised to follow the noise statistic
    double thrAdapt = 0.55; long nSeen = 0;   // until 100 scores are in, a fixed high threshold
    static constexpr long kScoreRing = 6400;   // rows of sync scores kept: about 16 s
    std::vector<float> scores = std::vector<float>(kScoreRing, 0.f);
    std::vector<cf> work;

    explicit Impl(const MachineParams& p) : P(p), T(machineTiming(p.wpm, p.symbolsPerUnit)) {
        tsF = T.symbolSec * kFs / T.decim;
        tsI = (int)std::lround(tsF);
        fsd = kFs / T.decim;
        hop = std::max(1, (int)std::lround(tsF / 8));
        rowsPerSym = (int)std::lround(tsF / hop);
        N = 1; while (N < 2 * tsI) N <<= 1;
        fft = Fft(N);
        binHz = fsd / N;
        bin0 = (int)std::ceil(kMinHz / binHz);
        const double top = 0.45 * fsd;
        const int bmax = (int)std::floor((top - 3 * T.spacingHz) / binHz);
        nb = std::max(1, bmax - bin0 + 1);
        frac.assign((size_t)kRowRing * nb * 4, 0);
        kb.resize((size_t)nb * 4);
        for (int b = 0; b < nb; b++) for (int k = 0; k < 4; k++) kb[b * 4 + k] = (int)std::lround(((bin0 + b) * binHz + k * T.spacingHz) / binHz);
        // lowpass: pass to 0.45 fs', stop from 0.55 fs', Kaiser
        const double dw = 2 * kPi * 0.1 * fsd / kFs;
        const int nt = (int)std::ceil((50 - 7.95) / (2.285 * dw)) | 1;
        const double fc = 0.5 * (0.45 + 0.55) * fsd / kFs, beta = 4.55;
        auto i0 = [](double x) { double s = 1, t = 1; for (int k = 1; k < 30; k++) { t *= (x / 2 / k) * (x / 2 / k); s += t; } return s; };
        taps.resize(nt);
        double sum = 0;
        for (int i = 0; i < nt; i++) {
            const double m = i - (nt - 1) / 2.0, x = 2 * m / (nt - 1);
            const double sinc = m == 0 ? 2 * fc : std::sin(2 * kPi * fc * m) / (kPi * m);
            taps[i] = (float)(sinc * i0(beta * std::sqrt(std::max(0.0, 1 - x * x))) / i0(beta));
            sum += taps[i];
        }
        for (auto& t : taps) t = (float)(t / sum);
    }

    // tone energies |c|^2 of four tones over one symbol starting at sample position pos (absolute decimated index, may be fractional)
    void tones(double pos, double f0, double* e, cf* cc = nullptr) const {
        const long a = (long)std::llround(pos) - decBase;
        std::complex<double> acc[4] = {}, ph[4], st[4];
        for (int k = 0; k < 4; k++) { ph[k] = 1; st[k] = std::polar(1.0, -2 * kPi * (f0 + k * T.spacingHz) / fsd); }
        if (a < 0 || a + tsI > (long)dec.size()) { for (int k = 0; k < 4; k++) e[k] = 0; return; }
        for (int i = 0; i < tsI; i++) {
            const std::complex<double> x(dec[a + i].real(), dec[a + i].imag());
            for (int k = 0; k < 4; k++) { acc[k] += x * ph[k]; ph[k] *= st[k]; }
        }
        for (int k = 0; k < 4; k++) {
            const std::complex<double> c = acc[k] / (double)tsI;
            e[k] = std::norm(c);
            if (cc) cc[k] = cf((float)c.real(), (float)c.imag());
        }
    }
    double syncScore(const uint8_t* w, double pos, double f0) const {
        double s = 0;
        for (int i = 0; i < kSyncSymbols; i++) { double e[4]; tones(pos + i * tsF, f0, e); s += e[w[i]]; }
        return s;
    }

    void tryDecode(const Lock& L) {
        const uint8_t* w = sync().w[L.cls];
        double t0 = (double)L.start, f0 = L.baseHz;
        double best = -1;
        for (int pass = 0; pass < 2; pass++) {
            double bt = t0, bf = f0;
            for (int d = -hop; d <= hop; d += std::max(1, hop / 6)) { const double sc = syncScore(w, t0 + d, f0); if (sc > best) { best = sc; bt = t0 + d; bf = f0; } }
            t0 = bt;
            for (double df = -14; df <= 14; df += 3.5) { const double sc = syncScore(w, t0, f0 + df); if (sc > best) { best = sc; bf = f0 + df; } }
            f0 = bf;
        }
        // noise and tone level from the known sync symbols
        double es = 0, en = 0;
        for (int i = 0; i < kSyncSymbols; i++) { double e[4]; tones(t0 + i * tsF, f0, e); for (int k = 0; k < 4; k++) (k == w[i] ? es : en) += e[k]; }
        es /= kSyncSymbols; en /= 3.0 * kSyncSymbols;
        const double s2 = std::max(en, 1e-20);
        const double A = std::sqrt(std::max(es - s2, 0.5 * s2));
        const int np = payloadSymbols(L.cls);
        std::vector<float> llrSym((size_t)np * 2);
        std::vector<float> txl((size_t)np * 2);
        const int st = stride(np);
        for (int j = 0; j < np; j++) {
            double e[4], Lk[4];
            tones(t0 + (kSyncSymbols + j) * tsF, f0, e);
            for (int k = 0; k < 4; k++) Lk[k] = lnI0(2 * A * std::sqrt(e[k]) / s2);
            auto lse = [&](int a, int b) { const double m = std::max(Lk[a], Lk[b]); return m + std::log(std::exp(Lk[a] - m) + std::exp(Lk[b] - m)); };
            // tone k carries gray bits g = kUngray[k]: msb = g>>1, lsb = g&1
            double l1 = -1e30, l0 = -1e30, m1 = -1e30, m0 = -1e30;
            (void)l1; (void)l0; (void)m1; (void)m0;
            int tone1[2], tone0[2]; int n1 = 0, n0 = 0;
            for (int k = 0; k < 4; k++) { if (kUngray[k] >> 1) tone1[n1++] = k; else tone0[n0++] = k; }
            const float msb = (float)(lse(tone1[0], tone1[1]) - lse(tone0[0], tone0[1]));
            n1 = n0 = 0;
            for (int k = 0; k < 4; k++) { if (kUngray[k] & 1) tone1[n1++] = k; else tone0[n0++] = k; }
            const float lsb = (float)(lse(tone1[0], tone1[1]) - lse(tone0[0], tone0[1]));
            const int m = (int)((long)j * st % np);   // coded symbol m was sent at time j
            txl[2 * m] = msb; txl[2 * m + 1] = lsb;
        }
        const auto bits = viterbi(txl);
        const int Nc = kClassChars[L.cls];
        const size_t nb2 = (kCallChars + Nc) * 6;
        std::vector<uint8_t> bytes;
        for (size_t i = 0; i < nb2; i += 6) { int v = 0; for (int b = 0; b < 6; b++) v = (v << 1) | bits[i + b]; bytes.push_back((uint8_t)v); }
        unsigned rc = 0;
        for (int b = 0; b < 16; b++) rc = (rc << 1) | bits[nb2 + b];
        if (rc != crc16(bytes.data(), bytes.size())) return;
        MachineFrame f;
        for (int i = 0; i < kCallChars; i++) f.callsign += charOf(bytes[i]);
        for (int i = 0; i < Nc; i++) f.text += charOf(bytes[kCallChars + i]);
        while (!f.callsign.empty() && f.callsign.back() == ' ') f.callsign.pop_back();
        while (!f.text.empty() && f.text.back() == ' ') f.text.pop_back();
        f.baseHz = f0;
        // tone power against noise in 2.5 kHz: noise per Hz = s2 * tsF / fsd
        const double psd = s2 * tsF / fsd;
        f.snrDb = 10 * std::log10(std::max(es - s2, 1e-20) / (psd * 2500.0));
        done.push_back(f);
    }

    void row() {   // spectrogram row nextRow, its window is [row*hop, row*hop + tsI)
        const long a = nextRow * hop - decBase;
        std::vector<cf>& buf = work;
        buf.assign(N, cf(0, 0));
        for (int i = 0; i < tsI; i++) buf[i] = dec[a + i];
        fft.forward(buf.data());
        float* fr = &frac[(size_t)(nextRow % kRowRing) * nb * 4];
        for (int b = 0; b < nb; b++) {
            float e[4], s = 1e-30f;
            for (int k = 0; k < 4; k++) { e[k] = std::norm(buf[kb[b * 4 + k] % N]); s += e[k]; }
            for (int k = 0; k < 4; k++) fr[b * 4 + k] = e[k] / s;
        }
        const long span = (long)std::lround((kSyncSymbols - 1) * tsF / hop);
        const long r0 = nextRow - span;
        nextRow++;
        if (r0 < 0 || nextRow - r0 > kRowRing - 2) return;
        double m = 0; int mb = 0, mc = 0;
        for (int c = 0; c < 4; c++) {
            const uint8_t* w = sync().w[c];
            long rr[kSyncSymbols];
            for (int i = 0; i < kSyncSymbols; i++) rr[i] = r0 + (long)std::lround(i * tsF / hop);
            for (int b = 0; b < nb; b++) {
                double s = 0;
                for (int i = 0; i < kSyncSymbols; i++) s += frac[(size_t)(rr[i] % kRowRing) * nb * 4 + b * 4 + w[i]];
                s /= kSyncSymbols;
                if (s > m) { m = s; mb = b; mc = c; }
            }
        }
        if (std::abs(r0 - lastLockRow) <= 3 * rowsPerSym && std::abs(mb - lastLockBin) <= 3) m = 0;   // the same peak again
        // the best score of noise alone depends on the band and on the speed: take the threshold from the last 16 s of scores, just above their top 0.1 %
        // (a frame is only a few of those rows, so it does not lift it)
        if (m > 0) {
            scores[nSeen % kScoreRing] = (float)m; nSeen++;
            if (nSeen >= 100 && nSeen % 16 == 0) {
                std::vector<float> v(scores.begin(), scores.begin() + std::min<long>(nSeen, kScoreRing));
                const size_t k = (size_t)(0.999 * (v.size() - 1));
                std::nth_element(v.begin(), v.begin() + k, v.end());
                thrAdapt = v[k] + kSyncMargin + 0.6 / std::sqrt((double)v.size());   // fewer scores: a wider margin
            }
        }
        const double thrNow = std::max(thr, thrAdapt);
        if (m > thrNow && m > bestM) { bestM = m; bestRow = r0; bestBin = mb; bestCls = mc; since = 0; }
        else if (bestRow >= 0 && ++since >= rowsPerSym + 2) {
            Lock L;
            L.start = bestRow * hop;
            L.baseHz = (bin0 + bestBin) * binHz;
            L.cls = bestCls;
            L.endNeeded = L.start + (long)std::ceil((kSyncSymbols + payloadSymbols(bestCls)) * tsF) + 2 * hop + 2;
            pending.push_back(L);
            nlocks++;            lastLockRow = bestRow; lastLockBin = bestBin;
            bestRow = -1; bestM = 0;
        }
    }

    void push(const cf* x, size_t n) {
        in.insert(in.end(), x, x + n);
        const size_t nt = taps.size();
        while (in.size() >= inPos + nt) {
            cf s(0, 0);
            const cf* p = &in[inPos];
            for (size_t k = 0; k < nt; k++) s += p[k] * taps[k];
            dec.push_back(s);
            decCount++;
            inPos += T.decim;
        }
        in.erase(in.begin(), in.begin() + inPos);
        inPos = 0;
        // note: inPos was advanced past consumed samples; the erase above keeps the tail
        while (nextRow * hop + tsI <= decCount) row();
        for (size_t i = 0; i < pending.size();) {
            if (pending[i].endNeeded <= decCount) { const Lock L = pending[i]; pending.erase(pending.begin() + i); tryDecode(L); }
            else i++;
        }
        // trim the sample history
        long keep = nextRow * hop - 2 * tsI;
        for (const Lock& L : pending) keep = std::min(keep, L.start - 2 * hop - 2);
        keep = std::min(keep, decCount - (long)tsI);
        if (keep - decBase > 20000) {
            dec.erase(dec.begin(), dec.begin() + (keep - decBase));
            decBase = keep;
        }
    }
};

MachineRx::MachineRx(const MachineParams& p) : p_(new Impl(p)) {}
MachineRx::~MachineRx() = default;
void MachineRx::push(const cf* x, size_t n) { p_->push(x, n); }
std::vector<MachineFrame> MachineRx::take() { auto r = std::move(p_->done); p_->done.clear(); return r; }
int MachineRx::locks() const { return p_->nlocks; }

}  // namespace dect2::kacw
