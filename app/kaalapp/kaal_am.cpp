// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KAAL-AM and plain USB: the broadcast processing, the modulator and the KAAL receiver's demodulator (layout in kaal_am.h).
#include "kaal_am.h"
#include <algorithm>
#include <cmath>
#include <deque>

namespace kaalapp {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kFs = kKaalAmRate;
constexpr int kTaps = 511;   // the band-edge FIRs: 480 Hz transitions, about 80 dB down

// RBJ biquad, direct form 1, one channel
struct Biquad {
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, x1 = 0, x2 = 0, y1 = 0, y2 = 0;
    void set(double B0, double B1, double B2, double A0, double A1, double A2) { b0 = B0 / A0; b1 = B1 / A0; b2 = B2 / A0; a1 = A1 / A0; a2 = A2 / A0; }
    static Biquad lowpass(double f, double q) { Biquad b; const double w = 2 * kPi * f / kFs, c = std::cos(w), al = std::sin(w) / (2 * q); b.set((1 - c) / 2, 1 - c, (1 - c) / 2, 1 + al, -2 * c, 1 - al); return b; }
    static Biquad highpass(double f, double q) { Biquad b; const double w = 2 * kPi * f / kFs, c = std::cos(w), al = std::sin(w) / (2 * q); b.set((1 + c) / 2, -(1 + c), (1 + c) / 2, 1 + al, -2 * c, 1 - al); return b; }
    static Biquad bandpass(double lo, double hi) {   // constant 0 dB peak gain
        Biquad b; const double f = std::sqrt(lo * hi), q = f / (hi - lo), w = 2 * kPi * f / kFs, c = std::cos(w), al = std::sin(w) / (2 * q);
        b.set(al, 0, -al, 1 + al, -2 * c, 1 - al); return b;
    }
    static Biquad shelf(double f, double db, bool low) {
        Biquad b; const double A = std::pow(10.0, db / 40), w = 2 * kPi * f / kFs, c = std::cos(w), s = std::sin(w), al = s / 2 * std::sqrt(2.0), sq = 2 * std::sqrt(A) * al;
        if (low) b.set(A * ((A + 1) - (A - 1) * c + sq), 2 * A * ((A - 1) - (A + 1) * c), A * ((A + 1) - (A - 1) * c - sq), (A + 1) + (A - 1) * c + sq, -2 * ((A - 1) + (A + 1) * c), (A + 1) + (A - 1) * c - sq);
        else b.set(A * ((A + 1) + (A - 1) * c + sq), -2 * A * ((A - 1) + (A + 1) * c), A * ((A + 1) + (A - 1) * c - sq), (A + 1) - (A - 1) * c + sq, 2 * ((A - 1) - (A + 1) * c), (A + 1) - (A - 1) * c - sq);
        return b;
    }
    double run(double x) { const double y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2; x2 = x1; x1 = x; y2 = y1; y1 = y; return y; }
    void clear() { x1 = x2 = y1 = y2 = 0; }
};

// one pole, time constant tau seconds
struct Smooth {
    double a = 0, y = 0;
    void set(double tau) { a = 1 - std::exp(-1.0 / (tau * kFs)); }
    double run(double x) { y += a * (x - y); return y; }
};

// feed-forward RMS compressor: the gain is computed from a side signal and applied to any number of signals
struct Compressor {
    Smooth pw, gs;
    double thr = 0.1, slope = 0;
    void set(double thrDb, double ratio, double win, double smooth) { thr = std::pow(10.0, thrDb / 20); slope = 1 / ratio - 1; pw.set(win / 2); gs.set(smooth / 2); gs.y = 1; }
    double gain(double side) {
        const double r = std::sqrt(pw.run(side * side) + 1e-12);
        return gs.run(r > thr ? std::pow(r / thr, slope) : 1.0);
    }
};

// slow level control towards a target RMS; frozen in silence
struct Leveller {
    Smooth pw;
    double target = 0.2, g = 1, lo = 0.05, hi = 40;
    void set(double t, double tau) { target = t; pw.set(tau); pw.y = t * t; }
    double gain(double side) {
        const double p = pw.run(side * side);
        if (p > 1e-8) g = std::max(lo, std::min(hi, target / std::sqrt(p)));
        return g;
    }
};

// Kaiser-windowed sinc lowpass (cutoff fc at the 6 dB point), unit DC gain
std::vector<double> kaiserLowpass(double fc, int n, double beta) {
    auto i0 = [](double x) { double s = 1, t = 1; for (int k = 1; k < 30; k++) { t *= (x / 2) / k; s += t * t; } return s; };
    std::vector<double> h((size_t)n);
    const double m = (n - 1) / 2.0;
    double sum = 0;
    for (int i = 0; i < n; i++) {
        const double t = i - m, sinc = t == 0 ? 2 * fc / kFs : std::sin(2 * kPi * fc / kFs * t) / (kPi * t);
        const double r = t / m;
        h[(size_t)i] = sinc * i0(beta * std::sqrt(std::max(0.0, 1 - r * r))) / i0(beta);
        sum += h[(size_t)i];
    }
    for (double& v : h) v /= sum;
    return h;
}

// a band on the positive (or negative) frequencies only: the lowpass shifted up to the band's centre. Real input -> 0.5 x the analytic signal of the band.
std::vector<std::complex<double>> complexBand(double lo, double hi, bool negative = false) {
    const std::vector<double> lp = kaiserLowpass((hi - lo) / 2, kTaps, 8.0);
    const double c = (negative ? -1 : 1) * (lo + hi) / 2, m = (kTaps - 1) / 2.0;
    std::vector<std::complex<double>> h(lp.size());
    for (size_t i = 0; i < lp.size(); i++) h[i] = lp[i] * std::polar(1.0, 2 * kPi * c / kFs * ((double)i - m));
    return h;
}

// a delay line of the last kTaps inputs, kept twice over so a window is always contiguous
template <typename T> struct Line {
    std::vector<T> buf = std::vector<T>(2 * kTaps, T(0));
    size_t pos = 0;
    const T* push(T x) { buf[pos] = buf[pos + kTaps] = x; pos = (pos + 1) % kTaps; return buf.data() + pos; }   // oldest first
    void clear() { std::fill(buf.begin(), buf.end(), T(0)); pos = 0; }
};

}  // namespace

// ---------------------------------------------------------------- processing + modulation
struct KaalAmModulator::Impl {
    KaalAmMode mode;
    Biquad hp[2], shLow[2], shHigh[2], exIn, exOut, exRef, lo1[2], lo2[2], hi1[2], hi2[2], mlo1, mlo2, mhi1, mhi2;
    Leveller inLev, outLev;
    Compressor cLo, cMid, cHi;
    Smooth exRefPw, exPw;
    // lookahead limiter on M: gain from a running minimum over 2n, averaged over n; the programme is delayed 1.5 n
    static constexpr int kLook = 192;
    std::deque<std::pair<uint64_t, double>> minQ;
    std::vector<double> avgBuf = std::vector<double>(kLook, 1.0);
    double avgSum = kLook;
    size_t avgPos = 0;
    std::vector<float> delL = std::vector<float>(kLook * 3 / 2 + 1, 0.f), delR = delL;
    size_t delPos = 0;
    uint64_t t = 0;
    std::vector<double> hM;
    std::vector<std::complex<double>> hExt, hSide, hUsb;
    Line<double> lineM, lineS;
    double phSide = 0;
    std::vector<float> lastM, lastS;

    explicit Impl(KaalAmMode md) : mode(md) {
        hM = kaiserLowpass(kKaalAmAudioHz, kTaps, 8.0);
        hExt = complexBand(kKaalAmExtLoHz, kKaalAmExtHiHz);
        hSide = complexBand(kKaalAmSideLoHz, kKaalAmSideHiHz);
        hUsb = complexBand(kKaalUsbLoHz, kKaalUsbHiHz);
        reset();
    }
    void reset() {
        for (int c = 0; c < 2; c++) {
            hp[c] = Biquad::highpass(28, 0.7071);
            shLow[c] = Biquad::shelf(150, 4.0, true);      // warm: fuller bass
            shHigh[c] = Biquad::shelf(2600, -1.5, false);  // warm: a gentler top
            lo1[c] = lo2[c] = Biquad::lowpass(200, 0.7071);    // Linkwitz-Riley crossovers; the middle band is the rest, so the bands add up exactly
            hi1[c] = hi2[c] = Biquad::highpass(2500, 0.7071);
        }
        mlo1 = mlo2 = Biquad::lowpass(200, 0.7071);
        mhi1 = mhi2 = Biquad::highpass(2500, 0.7071);
        exIn = Biquad::bandpass(1500, 3500);
        exOut = Biquad::bandpass(4000, 7000);
        exRef = Biquad::bandpass(4000, 7000);
        exRefPw.set(1.0); exPw.set(1.0);
        inLev.set(0.2, 3.0);
        outLev.set(0.30, 3.0); outLev.lo = 0.2; outLev.hi = 8;
        cLo.set(-22, 2.0, 0.08, 0.25);
        cMid.set(-24, 1.75, 0.05, 0.15);
        cHi.set(-30, 1.75, 0.03, 0.10);
        minQ.clear();
        std::fill(avgBuf.begin(), avgBuf.end(), 1.0); avgSum = kLook; avgPos = 0;
        std::fill(delL.begin(), delL.end(), 0.f); std::fill(delR.begin(), delR.end(), 0.f); delPos = 0;
        t = 0; lineM.clear(); lineS.clear(); phSide = 0;
    }

    // one stereo frame of broadcast processing; the result is 1.5 n late (the limiter's lookahead)
    void processFrame(float inL, float inR, double& M, double& S) {
        double x[2] = {hp[0].run(inL), hp[1].run(inR)};
        const double g0 = inLev.gain((x[0] + x[1]) / 2);
        for (double& v : x) v *= g0;
        // exciter: harmonics of the 1.5 - 3.5 kHz band rebuilt at 4 - 7 kHz, at a fixed share of what is already there (warm: little)
        const double m0 = (x[0] + x[1]) / 2;
        const double ex = exOut.run(std::tanh(4 * exIn.run(m0)));
        const double ref = exRef.run(m0);
        const double exGain = 0.04 * 2 * std::sqrt(exRefPw.run(ref * ref) / (exPw.run(ex * ex) + 1e-12));
        for (int c = 0; c < 2; c++) x[c] = shHigh[c].run(shLow[c].run(x[c] + ex * std::min(exGain, 4.0)));
        // three bands, the gains from M's bands (the same on both channels: the stereo image holds)
        double lo[2], hi[2], mid[2];
        for (int c = 0; c < 2; c++) { lo[c] = lo2[c].run(lo1[c].run(x[c])); hi[c] = hi2[c].run(hi1[c].run(x[c])); mid[c] = x[c] - lo[c] - hi[c]; }
        const double mLo = (lo[0] + lo[1]) / 2, mHi = (hi[0] + hi[1]) / 2, mMid = (mid[0] + mid[1]) / 2;
        const double gl = cLo.gain(mLo), gm = cMid.gain(mMid), gh = cHi.gain(mHi);
        double y[2];
        for (int c = 0; c < 2; c++) y[c] = gl * lo[c] + gm * mid[c] + gh * hi[c];
        const double g1 = outLev.gain((y[0] + y[1]) / 2);
        y[0] *= g1; y[1] *= g1;
        // the limiter: M's peaks stay within +130 % / -96 %
        const double m = (y[0] + y[1]) / 2;
        const double lim = std::min(1.0, m > 0 ? 1.30 / std::max(m, 1e-9) : 0.96 / std::max(-m, 1e-9));
        while (!minQ.empty() && minQ.back().second >= lim) minQ.pop_back();
        minQ.emplace_back(t, lim);
        while (minQ.front().first + 2 * kLook <= t) minQ.pop_front();
        avgSum += minQ.front().second - avgBuf[avgPos];
        avgBuf[avgPos] = minQ.front().second;
        avgPos = (avgPos + 1) % kLook;
        const double gLim = avgSum / kLook;
        const size_t D = delL.size();
        const double dl = delL[delPos], dr = delR[delPos];
        delL[delPos] = (float)y[0]; delR[delPos] = (float)y[1];
        delPos = (delPos + 1) % D;
        t++;
        M = gLim * (dl + dr) / 2;
        S = gLim * (dl - dr) / 2;
    }

    void process(const float* lr, size_t frames, std::vector<dect2::cf32>& out) {
        lastM.resize(frames); lastS.resize(frames);
        out.reserve(out.size() + frames);
        const double wSide = 2 * kPi * kKaalAmSideCarrierHz / kFs;
        for (size_t i = 0; i < frames; i++) {
            double M, S;
            processFrame(lr[2 * i], lr[2 * i + 1], M, S);
            const double* wm = lineM.push(M);
            const double* ws = lineS.push(S);
            lastM[i] = (float)wm[(kTaps - 1) / 2];
            lastS[i] = (float)ws[(kTaps - 1) / 2];
            std::complex<double> z;
            if (mode == KaalAmMode::Usb) {
                std::complex<double> u = 0;
                for (int k = 0; k < kTaps; k++) u += hUsb[(size_t)(kTaps - 1 - k)] * wm[k];
                z = 2.0 * u;   // the whole sideband: as loud as the AM carrier's sidebands together
            } else {
                double m = 0;
                std::complex<double> e = 0, s = 0;
                for (int k = 0; k < kTaps; k++) {
                    const size_t j = (size_t)(kTaps - 1 - k);
                    m += hM[j] * wm[k];
                    e += hExt[j] * wm[k];
                    s += hSide[j] * ws[k];
                }
                m = std::max(-0.96, std::min(1.30, m));
                z = 1.0 + m + e + (std::conj(s) + kKaalAmPilotLevel) * std::polar(1.0, phSide);   // the pilot is the side's carrier
                phSide = std::remainder(phSide + wSide, 2 * kPi);
            }
            out.emplace_back((float)(z.real() * kKaalAmOutScale), (float)(z.imag() * kKaalAmOutScale));
        }
    }
};

KaalAmModulator::KaalAmModulator(KaalAmMode mode) : p_(new Impl(mode)) {}
KaalAmModulator::~KaalAmModulator() = default;
void KaalAmModulator::reset() { p_->reset(); }
void KaalAmModulator::process(const float* lr, size_t frames, std::vector<dect2::cf32>& out) { p_->process(lr, frames, out); }
const std::vector<float>& KaalAmModulator::lastM() const { return p_->lastM; }
const std::vector<float>& KaalAmModulator::lastS() const { return p_->lastS; }
int KaalAmModulator::delaySamples() { return Impl::kLook * 3 / 2 + 1 + (kTaps - 1) / 2; }

// ---------------------------------------------------------------- the KAAL receiver's demodulator
struct KaalAmDemodulator::Impl {
    std::vector<double> hM;
    std::vector<std::complex<double>> hExt, hSide;
    Line<std::complex<double>> line, lineSide;
    double ph = 0, w = 0, phSide = 0;
    std::complex<double> car = 0, pil = 0;
    Smooth carLp, amp, pilP, carP;
    std::complex<double> diffAcc = 0, prev = 0, blk = 0;
    size_t coarseN = 0, blkN = 0;
    bool lockedF = false, stereoF = false;
    double pilotDbV = -99;
    Smooth lockQ;

    Impl() {
        hM = kaiserLowpass(kKaalAmAudioHz + 150, kTaps, 8.0);
        hExt = complexBand(kKaalAmExtLoHz, kKaalAmExtHiHz);
        hSide = complexBand(kKaalAmSideLoHz, kKaalAmSideHiHz, true);   // S sits on the negative side once the subcarrier is moved to 0 Hz
        reset();
    }
    void reset() {
        line.clear(); lineSide.clear();
        ph = w = phSide = 0; car = pil = 0; prev = 0; diffAcc = 0; blk = 0; coarseN = 0; blkN = 0;
        carLp.set(0.004); amp.set(0.3); pilP.set(0.5); carP.set(0.3); lockQ.set(0.3);
        lockedF = stereoF = false; pilotDbV = -99;
    }
    void process(const dect2::cf32* iq, size_t n, std::vector<float>& lr) {
        lr.reserve(lr.size() + 2 * n);
        const double wSide = -2 * kPi * kKaalAmSideCarrierHz / kFs;
        for (size_t i = 0; i < n; i++) {
            const std::complex<double> x(iq[i].real(), iq[i].imag());
            // coarse frequency before the loop holds: means of 24 samples keep the carrier (+-1 kHz) and drop the one-sided parts (the extension, the
            // stereo side), which would pull the estimate; the phase step between those means over 0.2 s
            if (!lockedF) {
                blk += x;
                if (++blkN == 24) {
                    diffAcc += blk * std::conj(prev); prev = blk; blk = 0; blkN = 0;
                    if (++coarseN == 400) { w = std::arg(diffAcc) / 24; diffAcc = 0; coarseN = 0; }
                }
            }
            // carrier loop: the double-sided part is in phase with the carrier, so the narrow low-passed phase error sees only the carrier
            const std::complex<double> y = x * std::polar(1.0, -ph);
            car += carLp.a * (y - car);
            const double err = std::arg(car + std::complex<double>(1e-12, 0));
            w += 2e-6 * err;
            ph = std::remainder(ph + w + 2e-3 * err, 2 * kPi);
            const double A = std::max(1e-9, amp.run(std::abs(car)));
            const double q = lockQ.run(std::fabs(err));
            lockedF = q < 0.15 && std::abs(car) > 0.3 * std::sqrt(carP.run(std::norm(x)) + 1e-18);
            // M below 7.45 kHz: the envelope of the double-sided part; above it: the extension (twice its real part)
            const std::complex<double>* wy = line.push(y);
            double env = 0;
            std::complex<double> lp = 0, ext = 0;
            for (int k = 0; k < kTaps; k++) { const size_t j = (size_t)(kTaps - 1 - k); lp += hM[j] * wy[k]; ext += hExt[j] * wy[k]; }
            env = std::abs(lp);
            const double M = (env / A - 1) + 2 * ext.real() / A;
            // S: the pilot moved to 0 Hz and its phase taken out (it is the side's carrier), the band on the negative side, twice the real part of its conjugate
            const std::complex<double> ys = y * std::polar(1.0, phSide);
            phSide = std::remainder(phSide + wSide, 2 * kPi);
            pil += 0.0005 * (ys - pil);
            const std::complex<double> pu = std::abs(pil) > 1e-12 ? std::conj(pil) / std::abs(pil) : std::complex<double>(1, 0);
            const std::complex<double>* ws = lineSide.push(ys * pu);
            std::complex<double> s = 0;
            for (int k = 0; k < kTaps; k++) s += hSide[(size_t)(kTaps - 1 - k)] * ws[k];
            const double S = 2 * std::conj(s).real() / A;
            const double pr = pilP.run(std::norm(pil)) / (A * A);
            pilotDbV = (float)(10 * std::log10(pr + 1e-12));
            stereoF = lockedF && pilotDbV > -42;
            const double Sx = stereoF ? S : 0.0;
            lr.push_back((float)(M + Sx));
            lr.push_back((float)(M - Sx));
        }
    }
};

KaalAmDemodulator::KaalAmDemodulator() : p_(new Impl) {}
KaalAmDemodulator::~KaalAmDemodulator() = default;
void KaalAmDemodulator::reset() { p_->reset(); }
void KaalAmDemodulator::process(const dect2::cf32* iq, size_t n, std::vector<float>& lr) { p_->process(iq, n, lr); }
bool KaalAmDemodulator::locked() const { return p_->lockedF; }
bool KaalAmDemodulator::stereo() const { return p_->stereoF; }
double KaalAmDemodulator::carrierOffsetHz() const { return p_->w * kFs / (2 * kPi); }
float KaalAmDemodulator::pilotDb() const { return (float)p_->pilotDbV; }

}  // namespace kaalapp
