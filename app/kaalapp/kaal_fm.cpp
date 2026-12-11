// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KAAL-FM: the broadcast processing, the FM stereo + RDS modulator and the KAAL receiver's demodulator (layout in kaal_fm.h).
#include "kaal_fm.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <ctime>
#include <deque>
#include <mutex>

namespace kaalapp {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kFa = kKaalFmAudioRate;   // the processing runs at 48 kHz
constexpr double kFm = kKaalFmMpxRate;
constexpr int kUp = 19, kDown = 4;         // 48 kHz x 19 / 4 = 228 kHz
constexpr int kPolyTaps = 96;              // taps a phase of the 48 <-> 228 kHz filters (prototype at 912 kHz)
constexpr int kProto = kUp * kPolyTaps;    // 1824
constexpr int kDecTaps = kProto / kDown;   // 456: taps an output of the 228 -> 48 kHz decimator
constexpr int kInterpTaps = 63;            // 228 -> 456 kHz, delay 31 output samples
constexpr int kChanTaps = 127;             // the channel filter at 456 kHz (6 dB at 104 kHz), delay 63
constexpr int kMpxDelay = (kInterpTaps - 1 + kChanTaps - 1) / 4;   // 47 MPX samples from the MPX to the output's sample 2 j
constexpr int kBitSamples = 192;           // a RDS bit at 228 kHz
constexpr int kRdsSpan = 6;                // a RDS symbol's shaped pulse spans 6 bits
constexpr int kRdsDec = 24, kRdsTaps = 721;   // RDS: 9.5 kHz after the mix, 8 samples a bit
// the sidebands: the KAAL-M baseband (Generator::renderBaseband: RMS 0.283) at 22 dB under the FM part, moved to -+125 kHz (125 cycles in
// 456 samples at 456 kHz); 48 kHz <-> 456 kHz by 19 / 2 through the same 912 kHz prototype
constexpr double kBasebandRms = 0.283;
const double kSideGain = kKaalFmOutScale * std::pow(10.0, kKaalFmSideDb / 20) / kBasebandRms;
constexpr int kSideCycle = 456, kSideUp = 19, kSideDown = 2, kSideDecTaps = kProto / kSideDown;   // 912 inputs an output of the decimator
constexpr int kStairTaps = 63;
const std::complex<double>* sideCarrier() {   // D's (+125 kHz); C's is its conjugate
    static const std::vector<std::complex<double>> t = [] { std::vector<std::complex<double>> v; for (int i = 0; i < kSideCycle; i++) v.push_back(std::polar(1.0, 2 * kPi * kKaalFmSideHz / kKaalFmRate * i)); return v; }();
    return t.data();
}
// the stairs of D: 0 dB below -3 kHz (next to the FM signal), -5 dB to +3 kHz, -10 dB above (the outer side), a short linear-phase filter at
// 48 kHz (a KAAL-M receiver equalises it like any channel). C's are the mirror image (conjugate taps: H(-f)), brightest on its upper side.
const std::vector<std::complex<double>>& stairs(bool left) {
    static const std::vector<std::complex<double>> d = [] {
        const int nf = 512;
        std::vector<std::complex<double>> v(kStairTaps);
        for (int n = 0; n < kStairTaps; n++) {
            std::complex<double> a = 0;
            for (int k = 0; k < nf; k++) {
                const double f = (k - nf / 2) * (double)kKaalFmAudioRate / nf;
                const double g = std::pow(10.0, -kKaalFmStairDb / 20 * (f < -kKaalFmStairHz ? 0 : f < kKaalFmStairHz ? 1 : 2));
                a += g * std::polar(1.0, 2 * kPi * f / kKaalFmAudioRate * (n - (kStairTaps - 1) / 2));
            }
            v[(size_t)n] = a / (double)nf * (0.5 - 0.5 * std::cos(2 * kPi * (n + 1) / (kStairTaps + 1)));
        }
        double p = 0;   // unit power gain for white input
        for (const auto& c : v) p += std::norm(c);
        for (auto& c : v) c /= std::sqrt(p);
        return v;
    }();
    static const std::vector<std::complex<double>> c = [] { std::vector<std::complex<double>> v(d); for (auto& x : v) x = std::conj(x); return v; }();
    return left ? c : d;
}

// RBJ biquad, direct form 1, at 48 kHz
struct Biquad {
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, x1 = 0, x2 = 0, y1 = 0, y2 = 0;
    void set(double B0, double B1, double B2, double A0, double A1, double A2) { b0 = B0 / A0; b1 = B1 / A0; b2 = B2 / A0; a1 = A1 / A0; a2 = A2 / A0; }
    static Biquad lowpass(double f, double q) { Biquad b; const double w = 2 * kPi * f / kFa, c = std::cos(w), al = std::sin(w) / (2 * q); b.set((1 - c) / 2, 1 - c, (1 - c) / 2, 1 + al, -2 * c, 1 - al); return b; }
    static Biquad highpass(double f, double q) { Biquad b; const double w = 2 * kPi * f / kFa, c = std::cos(w), al = std::sin(w) / (2 * q); b.set((1 + c) / 2, -(1 + c), (1 + c) / 2, 1 + al, -2 * c, 1 - al); return b; }
    static Biquad bandpass(double lo, double hi) {
        Biquad b; const double f = std::sqrt(lo * hi), q = f / (hi - lo), w = 2 * kPi * f / kFa, c = std::cos(w), al = std::sin(w) / (2 * q);
        b.set(al, 0, -al, 1 + al, -2 * c, 1 - al); return b;
    }
    static Biquad shelf(double f, double db, bool low) {
        Biquad b; const double A = std::pow(10.0, db / 40), w = 2 * kPi * f / kFa, c = std::cos(w), s = std::sin(w), al = s / 2 * std::sqrt(2.0), sq = 2 * std::sqrt(A) * al;
        if (low) b.set(A * ((A + 1) - (A - 1) * c + sq), 2 * A * ((A - 1) - (A + 1) * c), A * ((A + 1) - (A - 1) * c - sq), (A + 1) + (A - 1) * c + sq, -2 * ((A - 1) + (A + 1) * c), (A + 1) + (A - 1) * c - sq);
        else b.set(A * ((A + 1) + (A - 1) * c + sq), -2 * A * ((A - 1) + (A + 1) * c), A * ((A + 1) + (A - 1) * c - sq), (A + 1) - (A - 1) * c + sq, 2 * ((A - 1) - (A + 1) * c), (A + 1) - (A - 1) * c - sq);
        return b;
    }
    double run(double x) { const double y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2; x2 = x1; x1 = x; y2 = y1; y1 = y; return y; }
};
struct Smooth {
    double a = 0, y = 0;
    void set(double tau) { a = 1 - std::exp(-1.0 / (tau * kFa)); }
    double run(double x) { y += a * (x - y); return y; }
};
struct Compressor {
    Smooth pw, gs;
    double thr = 0.1, slope = 0;
    void set(double thrDb, double ratio, double win, double smooth) { thr = std::pow(10.0, thrDb / 20); slope = 1 / ratio - 1; pw.set(win / 2); gs.set(smooth / 2); gs.y = 1; }
    double gain(double side) { const double r = std::sqrt(pw.run(side * side) + 1e-12); return gs.run(r > thr ? std::pow(r / thr, slope) : 1.0); }
};
struct Leveller {
    Smooth pw;
    double target = 0.2, g = 1, lo = 0.05, hi = 40;
    void set(double t, double tau) { target = t; pw.set(tau); pw.y = t * t; }
    double gain(double side) { const double p = pw.run(side * side); if (p > 1e-8) g = std::max(lo, std::min(hi, target / std::sqrt(p))); return g; }
};
// first-order emphasis at 48 kHz: the de-emphasis is the one-pole lowpass of time constant tau, the pre-emphasis its exact inverse
struct Emphasis {
    double a = 0, prev = 0;
    void set(double us) { a = std::exp(-1.0 / (us * 1e-6 * kFa)); prev = 0; }
    double pre(double x) { const double y = (x - a * prev) / (1 - a); prev = x; return y; }
    double de(double x) { prev = (1 - a) * x + a * prev; return prev; }
};

// Kaiser-windowed sinc lowpass (cutoff fc at the 6 dB point) at rate fs, DC gain `gain`
std::vector<double> kaiserLowpass(double fc, double fs, int n, double beta, double gain) {
    auto i0 = [](double x) { double s = 1, t = 1; for (int k = 1; k < 30; k++) { t *= (x / 2) / k; s += t * t; } return s; };
    std::vector<double> h((size_t)n);
    const double m = (n - 1) / 2.0;
    double sum = 0;
    for (int i = 0; i < n; i++) {
        const double t = i - m, sinc = t == 0 ? 2 * fc / fs : std::sin(2 * kPi * fc / fs * t) / (kPi * t), r = t / m;
        h[(size_t)i] = sinc * i0(beta * std::sqrt(std::max(0.0, 1 - r * r))) / i0(beta);
        sum += h[(size_t)i];
    }
    for (double& v : h) v *= gain / sum;
    return h;
}
// the 48 <-> 228 kHz prototype at 912 kHz: flat to 15 kHz, 6 dB at 16.25 kHz, 80 dB down from 17.5 kHz
const std::vector<double>& proto() { static const std::vector<double> h = kaiserLowpass(16250, kFa * kUp, kProto, 8.0, 1.0); return h; }

// the last n inputs, kept twice over so a window is always contiguous (oldest first)
template <typename T> struct Hist {
    std::vector<T> buf;
    size_t n = 0, pos = 0;
    explicit Hist(size_t len) : buf(2 * len, T(0)), n(len) {}
    const T* push(T x) { buf[pos] = buf[pos + n] = x; pos = (pos + 1) % n; return buf.data() + pos; }
    const T* window() const { return buf.data() + pos; }
    void clear() { std::fill(buf.begin(), buf.end(), T(0)); pos = 0; }
};

// float dot product in 4-wide vectors (SSE on x86, NEON on ARM; GCC and Clang): the filters' inner loop
typedef float V4 __attribute__((vector_size(16)));
inline float dot(const float* a, const float* b, int n) {
    V4 s0 = {0, 0, 0, 0}, s1 = s0;
    int k = 0;
    for (; k + 8 <= n; k += 8) {
        V4 a0, a1, b0, b1;
        std::memcpy(&a0, a + k, 16); std::memcpy(&a1, a + k + 4, 16); std::memcpy(&b0, b + k, 16); std::memcpy(&b1, b + k + 4, 16);
        s0 += a0 * b0; s1 += a1 * b1;
    }
    const V4 v = s0 + s1;
    float r = v[0] + v[1] + v[2] + v[3];
    for (; k < n; k++) r += a[k] * b[k];
    return r;
}
// the 48 kHz -> 912 kHz prototype as kUp phases, each reversed to run against a window oldest first, times kUp
const std::vector<float>& polyRev() {
    static const std::vector<float> t = [] {
        std::vector<float> v((size_t)kUp * kPolyTaps);
        for (int ph = 0; ph < kUp; ph++)
            for (int j = 0; j < kPolyTaps; j++) v[(size_t)(ph * kPolyTaps + j)] = (float)(proto()[(size_t)(ph + kUp * (kPolyTaps - 1 - j))] * kUp);
        return v;
    }();
    return t;
}
// the side blocks' own 48 -> 456 kHz filter (via 912 kHz): a block is only +-9.5 kHz wide, so 12 taps a phase do (flat to 14 kHz,
// 80 dB down from 34 kHz: the first image starts at 38.5 kHz), against the FM part's 96
constexpr int kSideTaps = 12;
const std::vector<float>& sidePolyRev() {
    static const std::vector<float> t = [] {
        const std::vector<double> h = kaiserLowpass(24000, kFa * kSideUp, kSideUp * kSideTaps, 8.0, 1.0);
        std::vector<float> v((size_t)kSideUp * kSideTaps);
        for (int ph = 0; ph < kSideUp; ph++)
            for (int j = 0; j < kSideTaps; j++) v[(size_t)(ph * kSideTaps + j)] = (float)(h[(size_t)(ph + kSideUp * (kSideTaps - 1 - j))] * kSideUp);
        return v;
    }();
    return t;
}
// cos and sin of a 32-bit phase (2^32 = one turn): a 4096-entry table, linearly interpolated (error under 4e-7)
struct SinCos {
    static constexpr int kBits = 12, kN = 1 << kBits;
    float c[kN + 1], s[kN + 1];
    SinCos() { for (int i = 0; i <= kN; i++) { c[i] = (float)std::cos(2 * kPi * i / kN); s[i] = (float)std::sin(2 * kPi * i / kN); } }
    void at(uint32_t ph, float& co, float& si) const {
        const uint32_t i = ph >> (32 - kBits);
        const float f = (float)(ph & ((1u << (32 - kBits)) - 1)) * (1.0f / (float)(1u << (32 - kBits)));
        co = c[i] + f * (c[i + 1] - c[i]); si = s[i] + f * (s[i + 1] - s[i]);
    }
};
const SinCos& sinCos() { static const SinCos t; return t; }

// ---- RDS (IEC 62106)
constexpr uint16_t kOffA = 0x0FC, kOffB = 0x198, kOffC = 0x168, kOffC2 = 0x350, kOffD = 0x1B4;
uint16_t rdsCheck(uint16_t info) {   // info x^10 mod g(x) = x^10 + x^8 + x^7 + x^5 + x^4 + x^3 + 1
    uint16_t reg = 0;
    for (int i = 15; i >= 0; i--) {
        const int fb = ((info >> i) & 1) ^ ((reg >> 9) & 1);
        reg = (uint16_t)((reg << 1) & 0x3FF);
        if (fb) reg ^= 0x1B9;
    }
    return reg;
}
uint32_t rdsBlock(uint16_t info, uint16_t offset) { return (uint32_t)info << 10 | (uint32_t)(rdsCheck(info) ^ offset); }
// the impulse response of the RDS data-shaping filter H(f) = cos(pi f td / 4), 0 <= f <= 2 / td
double rdsH(double t) {
    const double td = 1 / kKaalFmRdsBaud, a = kPi * td / 4;
    double b = 2 * kPi * t;
    if (std::fabs(a * a - b * b) < 1e-9 * a * a) b += 1e-6 * a;
    return 2 * a * std::cos(4 * kPi * t / td) / (a * a - b * b);
}
std::string fixed(const std::string& s, size_t n) { std::string o = s.substr(0, std::min(s.size(), n)); o.resize(n, ' '); return o; }

}  // namespace

// ---------------------------------------------------------------- processing + modulation
struct KaalFmModulator::Impl {
    double emphasisUs;
    unsigned sides;
    struct SideTx {   // one sideband block: stairs, 48 -> 456 kHz, moved to its offset, queued for the FM part's outputs
        bool left;
        Hist<float> stI{kStairTaps}, stQ{kStairTaps}, inI{kSideTaps}, inQ{kSideTaps};
        std::vector<float> sRe, sIm;                 // the stairs, reversed (oldest first)
        std::vector<std::complex<float>> lo;         // the carrier at its offset, times the block's gain
        int ph = 0, car = 0;
        std::deque<std::complex<float>> q;
        void clear() {
            stI.clear(); stQ.clear(); inI.clear(); inQ.clear(); ph = 0; car = 0; q.assign(2, 0.f);   // two ahead: never short of the FM part
            if (sRe.empty()) {
                const auto& hs = stairs(left);
                for (int j = 0; j < kStairTaps; j++) { sRe.push_back((float)hs[(size_t)(kStairTaps - 1 - j)].real()); sIm.push_back((float)hs[(size_t)(kStairTaps - 1 - j)].imag()); }
                for (int i = 0; i < kSideCycle; i++) { const std::complex<double> c = left ? std::conj(sideCarrier()[i]) : sideCarrier()[i]; lo.push_back(std::complex<float>(c * kSideGain)); }
            }
        }
        // the 456 kHz samples of one 48 kHz input (9 or 10)
        void frame(const dect2::cf32* b) {
            const float* wi = stI.push(b ? b->real() : 0.f);
            const float* wq = stQ.push(b ? b->imag() : 0.f);
            const float xr = dot(sRe.data(), wi, kStairTaps) - dot(sIm.data(), wq, kStairTaps);
            const float xi = dot(sRe.data(), wq, kStairTaps) + dot(sIm.data(), wi, kStairTaps);
            const float* ui = inI.push(xr);
            const float* uq = inQ.push(xi);
            const float* h = sidePolyRev().data();
            for (; ph < kSideUp; ph += kSideDown) {
                const float* hp = h + (size_t)ph * kSideTaps;
                q.push_back(std::complex<float>(dot(hp, ui, kSideTaps), dot(hp, uq, kSideTaps)) * lo[(size_t)car]);
                if (++car == kSideCycle) car = 0;
            }
            ph -= kSideUp;
        }
    } side[2] = {{true}, {false}};   // C, D
    Biquad hp[2], shLow[2], shHigh[2], exIn, exOut, exRef, lo1[2], lo2[2], hi1[2], hi2[2];
    Leveller inLev, outLev;
    Compressor cLo, cMid, cHi;
    Smooth exRefPw, exPw;
    Emphasis pre[2], preSide;
    // 48 -> 228 kHz
    Hist<float> inL{kPolyTaps}, inR{kPolyTaps};
    int nextPh = 0;
    // the lookahead limiter at 228 kHz on max(|L|, |R|): gain from a running minimum over 2 n, averaged over n; the programme delayed 1.5 n
    static constexpr int kLook = 456;
    std::deque<std::pair<uint64_t, double>> minQ;
    std::vector<double> avgBuf = std::vector<double>(kLook, 1.0);
    double avgSum = kLook;
    size_t avgPos = 0;
    std::vector<double> delL = std::vector<double>(kLook * 3 / 2 + 1, 0.0), delR = delL;
    size_t delPos = 0;
    uint64_t t = 0;
    int pilotPh = 0;   // 0..11: the pilot's phase in steps of 30 degrees
    // RDS
    std::vector<double> rdsW;
    std::mutex textMu;
    KaalFmText text;
    std::vector<uint8_t> bits;
    size_t bitPos = 0;
    int bitPh = 0;
    double sym[kRdsSpan] = {};
    double diff = 1;
    uint64_t group = 0, rtSent = 0;
    // 228 -> 456 kHz and the channel filter
    std::vector<float> iRev[2], hCf;   // 228 -> 456 kHz by phase (reversed, oldest first) and the channel filter
    Hist<float> mpxH{(kInterpTaps + 1) / 2};
    Hist<float> chI{kChanTaps}, chQ{kChanTaps};
    uint32_t fmPh = 0;
    Hist<float> lagMpx{kMpxDelay + 1}, lagMono{kMpxDelay + 1};
    std::vector<float> lastMpx, lastMono;

    Impl(double us, unsigned sd) : emphasisUs(us), sides(sd) {
        const std::vector<double> hI = kaiserLowpass(90000, kKaalFmRate, kInterpTaps, 8.0, 2.0);
        const std::vector<double> hC = kaiserLowpass(104000, kKaalFmRate, kChanTaps, 8.0, kKaalFmOutScale);
        const int nw = (kInterpTaps + 1) / 2;
        for (int ph = 0; ph < 2; ph++)
            for (int j = 0; j < nw; j++) { const int k = nw - 1 - j; iRev[ph].push_back(ph + 2 * k < kInterpTaps ? (float)hI[(size_t)(ph + 2 * k)] : 0.f); }
        for (double v : hC) hCf.push_back((float)v);
        // the biphase symbol: +h half a bit early, -h half a bit late, centred in a table 6 bits long; scaled so no bit pattern exceeds 1
        rdsW.resize((size_t)kBitSamples * kRdsSpan);
        const double td = 1 / kKaalFmRdsBaud;
        for (size_t i = 0; i < rdsW.size(); i++) { const double tau = ((double)i - (double)rdsW.size() / 2) / kFm; rdsW[i] = rdsH(tau + td / 4) - rdsH(tau - td / 4); }
        double worst = 0;
        for (int p = 0; p < kBitSamples; p++) { double s = 0; for (int j = 0; j < kRdsSpan; j++) s += std::fabs(rdsW[(size_t)(p + j * kBitSamples)]); worst = std::max(worst, s); }
        for (double& v : rdsW) v /= worst;
        reset();
    }
    void reset() {
        for (int c = 0; c < 2; c++) {
            hp[c] = Biquad::highpass(30, 0.7071);
            shLow[c] = Biquad::shelf(150, 3.0, true);
            shHigh[c] = Biquad::shelf(4000, -1.0, false);
            lo1[c] = lo2[c] = Biquad::lowpass(200, 0.7071);
            hi1[c] = hi2[c] = Biquad::highpass(2500, 0.7071);
            pre[c].set(emphasisUs);
        }
        preSide.set(emphasisUs);
        exIn = Biquad::bandpass(2000, 4500);
        exOut = Biquad::bandpass(6000, 12000);
        exRef = Biquad::bandpass(6000, 12000);
        exRefPw.set(1.0); exPw.set(1.0);
        inLev.set(0.2, 3.0);
        outLev.set(0.22, 3.0); outLev.lo = 0.2; outLev.hi = 8;
        cLo.set(-22, 2.0, 0.08, 0.25);
        cMid.set(-24, 1.75, 0.05, 0.15);
        cHi.set(-24, 2.0, 0.02, 0.06);   // fed with the pre-emphasised top: it keeps the emphasis from driving the limiter
        inL.clear(); inR.clear(); nextPh = 0;
        side[0].clear(); side[1].clear();
        minQ.clear(); std::fill(avgBuf.begin(), avgBuf.end(), 1.0); avgSum = kLook; avgPos = 0;
        std::fill(delL.begin(), delL.end(), 0.0); std::fill(delR.begin(), delR.end(), 0.0); delPos = 0; t = 0; pilotPh = 0;
        bits.clear(); bitPos = 0; bitPh = 0; for (double& v : sym) v = 0; diff = 1; group = 0; rtSent = 0;
        mpxH.clear(); chI.clear(); chQ.clear(); fmPh = 0; lagMpx.clear(); lagMono.clear();
    }

    // one stereo frame of the broadcast processing at 48 kHz, pre-emphasised
    void processFrame(float inl, float inr, double& L, double& R) {
        double x[2] = {hp[0].run(inl), hp[1].run(inr)};
        const double g0 = inLev.gain((x[0] + x[1]) / 2);
        for (double& v : x) v *= g0;
        const double m0 = (x[0] + x[1]) / 2;
        const double ex = exOut.run(std::tanh(4 * exIn.run(m0)));
        const double ref = exRef.run(m0);
        const double exGain = 0.04 * 2 * std::sqrt(exRefPw.run(ref * ref) / (exPw.run(ex * ex) + 1e-12));
        for (int c = 0; c < 2; c++) x[c] = shHigh[c].run(shLow[c].run(x[c] + ex * std::min(exGain, 4.0)));
        double lo[2], hi[2], mid[2];
        for (int c = 0; c < 2; c++) { lo[c] = lo2[c].run(lo1[c].run(x[c])); hi[c] = hi2[c].run(hi1[c].run(x[c])); mid[c] = x[c] - lo[c] - hi[c]; }
        const double gl = cLo.gain((lo[0] + lo[1]) / 2), gm = cMid.gain((mid[0] + mid[1]) / 2), gh = cHi.gain(preSide.pre((hi[0] + hi[1]) / 2));
        double y[2];
        for (int c = 0; c < 2; c++) y[c] = gl * lo[c] + gm * mid[c] + gh * hi[c];
        const double g1 = outLev.gain((y[0] + y[1]) / 2);
        L = pre[0].pre(y[0] * g1);
        R = pre[1].pre(y[1] * g1);
    }

    void nextGroup() {
        KaalFmText tx;
        { std::lock_guard<std::mutex> l(textMu); tx = text; }
        const uint64_t g = group++;
        const int pos = (int)(g % 8);
        uint16_t b = 0, c = 0, d = 0, low = 0, type = 0;
        const std::string ps = fixed(tx.ps, 8);
        std::string rt = tx.radioText.substr(0, std::min<size_t>(tx.radioText.size(), 64));
        if (rt.size() < 64) rt += '\r';
        const size_t nseg = (rt.size() + 3) / 4;
        rt.resize(nseg * 4, ' ');
        if (pos < 4) {   // 0A: PS, two characters a group; the stereo flag in the last segment's DI bit
            const int seg = pos;
            type = 0; low = (uint16_t)(1 << 3 | (seg == 3 ? 1 : 0) << 2 | seg);
            c = 0xE0CD;   // no alternative frequencies
            d = (uint16_t)((uint8_t)ps[(size_t)seg * 2] << 8 | (uint8_t)ps[(size_t)seg * 2 + 1]);
        } else if (pos == 7 && (g / 8) % 3 == 2) {   // 4A: the clock, every third cycle (about every 2 s)
            const uint32_t now = tx.utc ? tx.utc : (uint32_t)std::time(nullptr);
            const uint32_t m = now / 60 * 60, mjd = m / 86400 + 40587, hour = m % 86400 / 3600, minute = m % 3600 / 60;
            type = 4; low = (uint16_t)((mjd >> 15) & 3);
            c = (uint16_t)((mjd & 0x7FFF) << 1 | hour >> 4);
            d = (uint16_t)((hour & 15) << 12 | minute << 6);
        } else {   // 2A: RadioText, four characters a group
            const size_t seg = (size_t)(rtSent++ % nseg);
            type = 2; low = (uint16_t)seg;
            c = (uint16_t)((uint8_t)rt[seg * 4] << 8 | (uint8_t)rt[seg * 4 + 1]);
            d = (uint16_t)((uint8_t)rt[seg * 4 + 2] << 8 | (uint8_t)rt[seg * 4 + 3]);
        }
        b = (uint16_t)(type << 12 | (tx.pty & 31) << 5 | (low & 31));
        const uint32_t blocks[4] = {rdsBlock(tx.pi, kOffA), rdsBlock(b, kOffB), rdsBlock(c, kOffC), rdsBlock(d, kOffD)};
        bits.clear(); bitPos = 0;
        for (uint32_t w : blocks) for (int k = 25; k >= 0; k--) bits.push_back((uint8_t)((w >> k) & 1));
    }
    double rdsSample() {
        if (bitPh == 0) {   // a new bit: differential coding, then a biphase symbol of that sign
            if (bitPos >= bits.size()) nextGroup();
            if (bits[bitPos++]) diff = -diff;
            for (int k = kRdsSpan - 1; k > 0; k--) sym[k] = sym[k - 1];
            sym[0] = diff;
        }
        double v = 0;
        for (int j = 0; j < kRdsSpan; j++) v += sym[j] * rdsW[(size_t)(bitPh + j * kBitSamples)];
        bitPh = (bitPh + 1) % kBitSamples;
        return v;
    }

    // one MPX sample at 228 kHz from left and right (pre-emphasised, band-limited): limiter, stereo, pilot, RDS, then two output samples
    void mpxSample(double L, double R, std::vector<dect2::cf32>& out) {
        const double pk = std::max(std::fabs(L), std::fabs(R));
        const double lim = pk > 0.995 ? 0.995 / pk : 1.0;
        while (!minQ.empty() && minQ.back().second >= lim) minQ.pop_back();
        minQ.emplace_back(t, lim);
        while (minQ.front().first + 2 * kLook <= t) minQ.pop_front();
        avgSum += minQ.front().second - avgBuf[avgPos];
        avgBuf[avgPos] = minQ.front().second;
        avgPos = (avgPos + 1) % kLook;
        const double g = avgSum / kLook;
        const size_t D = delL.size();
        const double l = delL[delPos] * g, r = delR[delPos] * g;
        delL[delPos] = L; delR[delPos] = R;
        delPos = (delPos + 1) % D;
        t++;
        static const double cos12[12] = {1, 0.86602540378443865, 0.5, 0, -0.5, -0.86602540378443865, -1, -0.86602540378443865, -0.5, 0, 0.5, 0.86602540378443865};
        const double M = kKaalFmAudioLevel * (l + r) / 2, S = kKaalFmAudioLevel * (l - r) / 2;
        double mpx = M + S * cos12[(2 * pilotPh) % 12] + kKaalFmPilotLevel * cos12[pilotPh] + kKaalFmRdsLevel * rdsSample() * cos12[(3 * pilotPh) % 12];
        pilotPh = (pilotPh + 1) % 12;
        mpx = std::max(-1.0, std::min(1.0, mpx));
        lastMpx.push_back(lagMpx.push((float)mpx)[0]);
        lastMono.push_back(lagMono.push((float)M)[0]);
        const float* w = mpxH.push((float)mpx);   // (kInterpTaps + 1) / 2 = 32 MPX samples, oldest first
        static const double kTurn = 4294967296.0 * kKaalFmDeviationHz / kKaalFmRate;   // phase step (2^32 a turn) per unit of MPX
        for (int ph = 0; ph < 2; ph++) {
            const float y = dot(iRev[ph].data(), w, (kInterpTaps + 1) / 2);   // zero-stuffed output: the newest input sits at tap ph
            fmPh += (uint32_t)(int32_t)std::lrint((double)y * kTurn);
            float co, si;
            sinCos().at(fmPh, co, si);
            const float* ci = chI.push(co);
            const float* cq = chQ.push(si);
            std::complex<float> z(dot(hCf.data(), ci, kChanTaps), dot(hCf.data(), cq, kChanTaps));   // symmetric taps: no reversal needed
            for (int k = 0; k < 2; k++) if (sides & (1u << k) && !side[k].q.empty()) { z += side[k].q.front(); side[k].q.pop_front(); }
            out.emplace_back(z.real(), z.imag());
        }
    }

    void process(const float* lr, size_t frames, std::vector<dect2::cf32>& out, const dect2::cf32* c, const dect2::cf32* d) {
        lastMpx.clear(); lastMono.clear();
        out.reserve(out.size() + frames * 10);
        const float* h = polyRev().data();
        for (size_t i = 0; i < frames; i++) {
            double L, R;
            processFrame(lr[2 * i], lr[2 * i + 1], L, R);
            if (sides & kKaalFmSideC) side[0].frame(c ? c + i : nullptr);
            if (sides & kKaalFmSideD) side[1].frame(d ? d + i : nullptr);
            const float* wl = inL.push((float)L);
            const float* wr = inR.push((float)R);
            for (; nextPh < kUp; nextPh += kDown) {
                const float* hp = h + (size_t)nextPh * kPolyTaps;
                mpxSample(dot(hp, wl, kPolyTaps), dot(hp, wr, kPolyTaps), out);
            }
            nextPh -= kUp;
        }
    }
};

KaalFmModulator::KaalFmModulator(double us, unsigned sides) : p_(new Impl(us, sides)) {}
KaalFmModulator::~KaalFmModulator() = default;
void KaalFmModulator::reset() { p_->reset(); }
void KaalFmModulator::setText(const KaalFmText& t) { std::lock_guard<std::mutex> l(p_->textMu); p_->text = t; }
void KaalFmModulator::process(const float* lr, size_t frames, std::vector<dect2::cf32>& out, const dect2::cf32* c, const dect2::cf32* d, Timing*) { p_->process(lr, frames, out, c, d); }
unsigned KaalFmModulator::sides() const { return p_->sides; }
const std::vector<float>& KaalFmModulator::lastMpx() const { return p_->lastMpx; }
const std::vector<float>& KaalFmModulator::lastMono() const { return p_->lastMono; }

// ---------------------------------------------------------------- the KAAL receiver's demodulator
struct KaalFmDemodulator::Impl {
    double emphasisUs;
    std::vector<double> hC, hR;
    Hist<std::complex<double>> chan{kChanTaps};
    bool odd = false;
    std::complex<double> prev = 1;
    double dc = 0;
    // pilot PLL
    double th = 0, w = 0;
    std::complex<double> q = 0;
    double qa = 0, lvl = 0, errAvg = 1;
    bool stereoF = false;
    // 228 -> 48 kHz
    Hist<double> mH{kDecTaps}, sH{kDecTaps};
    int64_t inN = 0, outN = 0;
    Emphasis de[2];
    // the sidebands: each mixed down, 456 -> 48 kHz (2 up, 19 down through the 912 kHz prototype)
    unsigned sides = 0;
    struct SideRx {
        bool left;
        Hist<std::complex<double>> h{kSideDecTaps};
        int car = 0;
        int64_t in = 0, out = 0;
        std::vector<dect2::cf32> buf;
        void clear() { h.clear(); car = 0; in = out = 0; buf.clear(); }
        void sample(const dect2::cf32& v) {   // output m is due once the input at 912 kHz index 19 m has arrived (inputs sit at 2 i)
            const std::complex<double> lo = left ? sideCarrier()[car] : std::conj(sideCarrier()[car]);
            const std::complex<double>* w = h.push(std::complex<double>(v.real(), v.imag()) * lo);
            car = (car + 1) % kSideCycle;
            in++;
            const std::vector<double>& p = proto();
            while ((int64_t)kSideUp * out < (int64_t)kSideDown * in) {
                const int base = (int)((int64_t)kSideUp * out - (int64_t)kSideDown * (in - 1));
                std::complex<double> y = 0;
                for (int k = 0; k < kSideDecTaps; k++) y += p[(size_t)(base + kSideDown * k)] * w[kSideDecTaps - 1 - k];
                y *= (double)kSideDown / kSideGain;
                buf.emplace_back((float)y.real(), (float)y.imag());
                out++;
            }
        }
    } side[2] = {{true}, {false}};   // C, D
    // RDS
    Hist<std::complex<double>> rH{kRdsTaps};
    int rdsCount = 0;
    std::complex<double> sq = 0;
    double v8[8] = {};
    int ph8 = 0;
    double energy[8] = {}, lastSym = 0;
    uint32_t reg = 0;
    int synced = -1, blkBits = 0;   // -1: looking for block A; else the index of the block expected next
    uint16_t blk[4] = {};
    mutable std::mutex textMu;
    KaalFmText text;
    uint64_t groups = 0;
    char ps[8] = {}; int psMask = 0;
    char rt[64] = {}; uint32_t rtMask = 0; int rtAb = -1;

    explicit Impl(double us) : emphasisUs(us) {
        hC = kaiserLowpass(104000, kKaalFmRate, kChanTaps, 8.0, 1.0);
        hR = kaiserLowpass(2800, kFm, kRdsTaps, 8.0, 1.0);
        reset();
    }
    void reset() {
        chan.clear(); odd = false; prev = 1; dc = 0;
        th = 0; w = 2 * kPi * kKaalFmPilotHz / kFm; q = 0; qa = 1 - std::exp(-2 * kPi * 100 / kFm); lvl = 0; errAvg = 1; stereoF = false;
        mH.clear(); sH.clear(); inN = outN = 0; side[0].clear(); side[1].clear();
        for (Emphasis& e : de) e.set(emphasisUs);
        rH.clear(); rdsCount = 0; sq = 0; for (double& v : v8) v = 0; ph8 = 0; for (double& e : energy) e = 0; lastSym = 0;
        reg = 0; synced = -1; blkBits = 0;
        std::lock_guard<std::mutex> l(textMu);
        text = KaalFmText(); text.pi = 0; text.pty = 0; groups = 0; psMask = 0; rtMask = 0; rtAb = -1;
    }
    void group() {
        const uint16_t b = blk[1], c = blk[2], d = blk[3];
        const int type = b >> 12, ver = (b >> 11) & 1;
        std::lock_guard<std::mutex> l(textMu);
        groups++;
        text.pi = blk[0]; text.pty = (uint8_t)((b >> 5) & 31);
        if (type == 0) {
            const int seg = b & 3;
            ps[seg * 2] = (char)(d >> 8); ps[seg * 2 + 1] = (char)d;
            psMask |= 1 << seg;
            if (psMask == 15) text.ps = std::string(ps, 8);
        } else if (type == 2 && ver == 0) {
            const int ab = (b >> 4) & 1, seg = b & 15;
            if (ab != rtAb) { rtMask = 0; rtAb = ab; }
            rt[seg * 4] = (char)(c >> 8); rt[seg * 4 + 1] = (char)c; rt[seg * 4 + 2] = (char)(d >> 8); rt[seg * 4 + 3] = (char)d;
            rtMask |= 1u << seg;
            for (int s = 0; s < 16; s++) {   // complete: every segment up to the one with the end mark (or all 16)
                if (!(rtMask & (1u << s))) break;
                const std::string part(rt + s * 4, 4);
                const size_t e = part.find('\r');
                if (e != std::string::npos || s == 15) {
                    std::string all(rt, (size_t)s * 4 + (e == std::string::npos ? 4 : e));
                    while (!all.empty() && all.back() == ' ') all.pop_back();
                    text.radioText = all;
                    break;
                }
            }
        } else if (type == 4 && ver == 0) {
            const uint32_t mjd = (uint32_t)(b & 3) << 15 | c >> 1, hour = (uint32_t)(c & 1) << 4 | d >> 12, minute = (d >> 6) & 63;
            if (mjd >= 40587 && hour < 24 && minute < 60) text.utc = (mjd - 40587) * 86400 + hour * 3600 + minute * 60;
        }
    }
    void rdsBit(int bit) {
        reg = ((reg << 1) | (uint32_t)bit) & 0x3FFFFFF;
        auto offsetOf = [&] { return (uint16_t)(rdsCheck((uint16_t)(reg >> 10)) ^ (reg & 0x3FF)); };
        if (synced < 0) {
            if (offsetOf() == kOffA) { blk[0] = (uint16_t)(reg >> 10); synced = 1; blkBits = 0; }
            return;
        }
        if (++blkBits < 26) return;
        blkBits = 0;
        const uint16_t off = offsetOf();
        const bool ok = synced == 1 ? off == kOffB : synced == 2 ? (off == kOffC || off == kOffC2) : synced == 3 ? off == kOffD : off == kOffA;
        if (!ok) { synced = -1; return; }
        blk[synced] = (uint16_t)(reg >> 10);
        if (synced == 3) group();
        synced = (synced + 1) % 4;
    }
    void rdsSample(double mpx, double ph) {
        const std::complex<double>* win = rH.push(mpx * std::polar(1.0, -3 * ph));
        if (++rdsCount < kRdsDec) return;
        rdsCount = 0;
        std::complex<double> y = 0;
        for (int k = 0; k < kRdsTaps; k++) y += hR[(size_t)k] * win[k];
        // BPSK: the carrier phase from the square, the ambiguity is taken by the differential coding
        sq = 0.995 * sq + y * y;
        const double v = (y * std::polar(1.0, -std::arg(sq + 1e-30) / 2)).real();
        for (int k = 0; k < 7; k++) v8[k] = v8[k + 1];
        v8[7] = v;
        const double s = v8[0] + v8[1] + v8[2] + v8[3] - v8[4] - v8[5] - v8[6] - v8[7];   // the biphase symbol ending here
        energy[ph8] = 0.99 * energy[ph8] + std::fabs(s);
        int best = 0;
        for (int k = 1; k < 8; k++) if (energy[k] > energy[best]) best = k;
        if (ph8 == best) { rdsBit((s > 0) != (lastSym > 0) ? 1 : 0); lastSym = s; }
        ph8 = (ph8 + 1) % 8;
    }
    void mpxSample(double mpx, std::vector<float>& lr) {
        dc += 1e-4 * (mpx - dc);
        const double x = mpx - dc;
        // the pilot PLL
        const double th0 = th;   // this sample's pilot phase (th moves on to the next one below)
        q += qa * (x * std::polar(1.0, -th) - q);
        const double err = std::arg(q + 1e-30);
        w += 3e-7 * err;
        th = std::remainder(th + w + 8e-4 * err, 2 * kPi);
        lvl = 2 * std::abs(q);
        errAvg += 1e-4 * (std::fabs(err) - errAvg);
        stereoF = lvl > 0.03 && errAvg < 0.2;
        rdsSample(x, th0);
        const double* wm = mH.push(x);
        const double* ws = sH.push(2 * x * std::cos(2 * th0));
        inN++;
        const std::vector<double>& h = proto();
        // 48 kHz output m is due once the input at 912 kHz index 19 m has arrived (inputs sit at 4 i)
        while ((int64_t)kUp * outN < (int64_t)kDown * inN) {
            double m = 0, s = 0;
            // taps h[19 out - 4 i] for the inputs i in the window (newest i = inN - 1): base is in 0..3
            const int base = (int)((int64_t)kUp * outN - (int64_t)kDown * (inN - 1));
            for (int k = 0; k < kDecTaps; k++) {
                const int idx = base + kDown * k;   // input inN - 1 - k
                m += h[(size_t)idx] * wm[kDecTaps - 1 - k];
                s += h[(size_t)idx] * ws[kDecTaps - 1 - k];
            }
            m *= kDown; s *= kDown;
            const double S = stereoF ? s : 0.0;
            lr.push_back((float)de[0].de((m + S) / kKaalFmAudioLevel));
            lr.push_back((float)de[1].de((m - S) / kKaalFmAudioLevel));
            outN++;
        }
    }
    void process(const dect2::cf32* iq, size_t n, std::vector<float>& lr) {
        lr.reserve(lr.size() + n / 4);
        const std::vector<double>& h = proto();
        for (size_t i = 0; i < n; i++) {
            for (int k = 0; k < 2; k++) if (sides & (1u << k)) side[k].sample(iq[i]);
            const std::complex<double>* c = chan.push(std::complex<double>(iq[i].real(), iq[i].imag()));
            odd = !odd;
            if (!odd) continue;   // the channel filter's output at 228 kHz
            std::complex<double> z = 0;
            for (int k = 0; k < kChanTaps; k++) z += hC[(size_t)k] * c[k];
            const double f = std::arg(z * std::conj(prev)) * kFm / (2 * kPi * kKaalFmDeviationHz);
            prev = z;
            mpxSample(f, lr);
        }
    }
};

KaalFmDemodulator::KaalFmDemodulator(double us) : p_(new Impl(us)) {}
KaalFmDemodulator::~KaalFmDemodulator() = default;
void KaalFmDemodulator::reset() { p_->reset(); }
void KaalFmDemodulator::process(const dect2::cf32* iq, size_t n, std::vector<float>& lr) { p_->process(iq, n, lr); }
bool KaalFmDemodulator::stereo() const { return p_->stereoF; }
float KaalFmDemodulator::pilotLevel() const { return (float)p_->lvl; }
double KaalFmDemodulator::carrierOffsetHz() const { return p_->dc * kKaalFmDeviationHz; }
KaalFmText KaalFmDemodulator::text() const { std::lock_guard<std::mutex> l(p_->textMu); return p_->text; }
uint64_t KaalFmDemodulator::rdsGroups() const { std::lock_guard<std::mutex> l(p_->textMu); return p_->groups; }
void KaalFmDemodulator::setSides(unsigned sides) { p_->sides = sides; p_->side[0].clear(); p_->side[1].clear(); }
void KaalFmDemodulator::takeSide(unsigned side, std::vector<dect2::cf32>& out) {
    std::vector<dect2::cf32>& b = p_->side[side == kKaalFmSideC ? 0 : 1].buf;
    out.insert(out.end(), b.begin(), b.end());
    b.clear();
}

}  // namespace kaalapp
