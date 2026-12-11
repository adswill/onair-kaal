// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KAAL-AM and plain USB: the broadcast processing, the modulator and the KAAL receiver's demodulator (layout in kaal_am.h).
#include "kaal_am.h"
#include <algorithm>
#include <atomic>
#include <bitset>
#include <cmath>
#include <ctime>
#include <deque>
#include <mutex>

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

// ---- the station text channel: frames of [sync 0x1ACFFC1D][type][length][payload][CRC-16/CCITT of type, length, payload], bits MSB first
constexpr uint32_t kSync = 0x1ACFFC1Du;
constexpr int kSps = (int)(kFs / kKaalAmDataBaud);   // 80 samples a symbol at 48 kHz
constexpr int kSpan = 8;                              // the pulse spans 8 symbols
enum : uint8_t { kTypeName = 1, kTypeCall = 2, kTypeNow = 3, kTypeClock = 4 };

uint16_t crc16(const uint8_t* d, size_t n) {
    uint16_t c = 0xFFFF;
    for (size_t i = 0; i < n; i++) { c ^= (uint16_t)(d[i] << 8); for (int b = 0; b < 8; b++) c = (uint16_t)((c & 0x8000) ? (c << 1) ^ 0x1021 : c << 1); }
    return c;
}
// root raised cosine, roll-off 0.5, sps samples a symbol, span symbols long, unit energy
std::vector<double> rrc(int sps, int span) {
    const double b = 0.5;
    const int n = sps * span + 1;
    std::vector<double> h((size_t)n);
    double e = 0;
    for (int i = 0; i < n; i++) {
        const double t = (i - (n - 1) / 2.0) / sps;
        double v;
        if (std::fabs(t) < 1e-9) v = 1 - b + 4 * b / kPi;
        else if (std::fabs(std::fabs(4 * b * t) - 1) < 1e-9) v = b / std::sqrt(2.0) * ((1 + 2 / kPi) * std::sin(kPi / (4 * b)) + (1 - 2 / kPi) * std::cos(kPi / (4 * b)));
        else v = (std::sin(kPi * t * (1 - b)) + 4 * b * t * std::cos(kPi * t * (1 + b))) / (kPi * t * (1 - (4 * b * t) * (4 * b * t)));
        h[(size_t)i] = v; e += v * v;
    }
    for (double& v : h) v /= std::sqrt(e / sps);   // a symbol of amplitude 1 peaks near 1
    return h;
}
std::vector<uint8_t> textFrame(uint8_t type, const std::string& payload) {
    const size_t len = std::min<size_t>(payload.size(), 64);
    std::vector<uint8_t> f = {(uint8_t)(kSync >> 24), (uint8_t)(kSync >> 16), (uint8_t)(kSync >> 8), (uint8_t)kSync, type, (uint8_t)len};
    f.insert(f.end(), payload.begin(), payload.begin() + (long)len);
    const uint16_t c = crc16(f.data() + 4, f.size() - 4);
    f.push_back((uint8_t)(c >> 8)); f.push_back((uint8_t)c);
    return f;
}

// ---- the waterfall label: "<- USB EXTENSION" in 5 x 7 pixel letters, read top to bottom on a waterfall whose newest row is on top
const char* glyph(char ch) {   // 7 rows of 5, top row first
    switch (ch) {
    case '<': return "...#...#...#...#####.#.....#.....#.";
    case 'U': return "#...##...##...##...##...##...#.###.";
    case 'S': return ".#####....#.....###.....#....#####.";
    case 'B': return "####.#...##...#####.#...##...#####.";
    case 'E': return "######....#....####.#....#....#####";
    case 'X': return "#...##...#.#.#...#...#.#.#...##...#";
    case 'T': return "#####..#....#....#....#....#....#..";
    case 'N': return "#...###..##.#.##..###...##...##...#";
    case 'I': return ".###...#....#....#....#....#...###.";
    case 'O': return ".###.#...##...##...##...##...#.###.";
    default: return nullptr;
    }
}
std::vector<std::string> labelRows() {   // top to bottom
    std::vector<std::string> r;
    const std::string text = "<USB EXTENSION";
    for (size_t i = 0; i < text.size(); i++) {
        const char* g = glyph(text[i]);
        if (!g) { r.insert(r.end(), 3, "....."); continue; }   // the word gap: 3 + 2 rows
        if (i) r.insert(r.end(), text[i - 1] == '<' ? 3 : 2, ".....");
        for (int y = 0; y < 7; y++) r.emplace_back(g + 5 * y, 5);
    }
    r.insert(r.end(), 7, ".....");   // before the next arrow
    return r;
}
constexpr int kLabelCols = 5, kLabelTones = 320;                        // 320 tones a pixel, 2 Hz apart: solid on a waterfall at any zoom
constexpr int kLabelRow = (int)(kKaalAmLabelRowSec * kFs + 0.5);        // 12000 samples a pixel row
constexpr int kLabelPeriod = 24000;                                     // the tones sit on even whole Hz: they repeat every 0.5 s
constexpr int kLabelEdge = 480;                                         // half the raised-cosine edge: 20 ms in all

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
    // the station text: bits waiting, the differential symbol history, the pulse
    std::mutex textMu;
    KaalAmText text;
    std::vector<uint8_t> bits;
    size_t bitPos = 0;
    int rot = 0;
    double sym[kSpan] = {};
    double dstate = 1;
    int symPhase = 0;
    double phData = 0;
    std::vector<double> pulse = rrc(kSps, kSpan);
    // the label: the pixel rows in the order they are sent (the picture's bottom row first), one bit a column; one period of each column's tones
    std::vector<uint8_t> labRows;
    std::vector<std::complex<double>> labTab = std::vector<std::complex<double>>((size_t)kLabelCols * kLabelPeriod);
    uint64_t labT = 0;
    std::atomic<bool> labOn{true};
    double labGain = 1;
    std::complex<double> labelSample() {
        const size_t R = labRows.size(), r = (size_t)(labT / kLabelRow), u = (size_t)(labT % kLabelRow), ti = (size_t)(labT % kLabelPeriod);
        const uint8_t cur = labRows[r], prev = labRows[(r + R - 1) % R], next = labRows[(r + 1) % R];
        double w = -1;   // inside a raised-cosine edge: from the row before into this one, or from this one into the next
        uint8_t from = cur, to = cur;
        if (u < (size_t)kLabelEdge) { from = prev; w = 0.5 - 0.5 * std::cos(kPi * (double)(u + kLabelEdge) / (2 * kLabelEdge)); }
        else if (u >= (size_t)(kLabelRow - kLabelEdge)) { to = next; w = 0.5 - 0.5 * std::cos(kPi * (double)(u - (kLabelRow - kLabelEdge)) / (2 * kLabelEdge)); }
        std::complex<double> v = 0;
        for (int c = 0; c < kLabelCols; c++) {
            const double a = (from >> c) & 1, b = (to >> c) & 1, e = w < 0 ? a : a + (b - a) * w;
            if (e > 0) v += e * labTab[(size_t)c * kLabelPeriod + ti];
        }
        labT = (labT + 1) % ((uint64_t)R * kLabelRow);
        return v;
    }
    void nextFrame() {
        KaalAmText t;
        { std::lock_guard<std::mutex> l(textMu); t = text; }
        static const uint8_t order[] = {kTypeName, kTypeNow, kTypeCall, kTypeNow, kTypeClock};
        std::vector<uint8_t> f;
        for (int tries = 0; tries < 5 && f.empty(); tries++) {
            const uint8_t ty = order[rot++ % 5];
            const std::string& v = ty == kTypeName ? t.stationName : ty == kTypeCall ? t.callsign : t.nowPlaying;
            if (ty == kTypeClock) {
                const uint32_t now = t.utc ? t.utc : (uint32_t)std::time(nullptr);
                f = textFrame(kTypeClock, std::string{(char)(now >> 24), (char)(now >> 16), (char)(now >> 8), (char)now});
            } else if (!v.empty()) f = textFrame(ty, v);
        }
        bits.clear(); bitPos = 0;
        for (uint8_t b : f) for (int k = 7; k >= 0; k--) bits.push_back((uint8_t)((b >> k) & 1));
        for (int k = 0; k < 8; k++) bits.push_back(0);   // a short gap between frames
    }
    // one sample of the text subcarrier at 0 Hz (shifted to its place by the caller)
    double dataSample() {
        if (symPhase == 0) {   // a new symbol: DBPSK, a 1 flips the phase
            if (bitPos >= bits.size()) nextFrame();
            if (bits[bitPos++]) dstate = -dstate;
            for (int k = kSpan - 1; k > 0; k--) sym[k] = sym[k - 1];
            sym[0] = dstate;
        }
        double v = 0;
        for (int k = 0; k < kSpan; k++) v += sym[k] * pulse[(size_t)(symPhase + k * kSps)];
        symPhase = (symPhase + 1) % kSps;
        return v;
    }

    explicit Impl(KaalAmMode md) : mode(md) {
        hM = kaiserLowpass(kKaalAmAudioHz, kTaps, 8.0);
        hExt = complexBand(kKaalAmExtLoHz, kKaalAmExtHiHz);
        hSide = complexBand(kKaalAmSideLoHz, kKaalAmSideHiHz);
        hUsb = complexBand(kKaalUsbLoHz, kKaalUsbHiHz);
        const std::vector<std::string> pic = labelRows();
        for (size_t i = pic.size(); i-- > 0;) {
            uint8_t b = 0;
            for (int c = 0; c < kLabelCols; c++) if (pic[i][(size_t)c] == '#') b |= (uint8_t)(1 << c);
            labRows.push_back(b);
        }
        // each pixel: 320 tones across its 640 Hz with random phases, so it looks like solid noise (a quadratic phase law sweeps and shows as lines)
        uint64_t rs = 0x9E3779B97F4A7C15ull;   // splitmix64: fixed, so the label is the same every run
        auto phaseRnd = [&rs] { uint64_t z = (rs += 0x9E3779B97F4A7C15ull); z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull; z = (z ^ (z >> 27)) * 0x94D049BB133111EBull; return (double)((z ^ (z >> 31)) >> 11) / 9007199254740992.0; };
        const int N = kLabelCols * kLabelTones;
        const double step = (kKaalAmLabelHiHz - kKaalAmLabelLoHz) / N, amp = kKaalAmLabelLevel / std::sqrt((double)kLabelTones);
        for (int k = 0; k < N; k++) {
            const double f = kKaalAmLabelLoHz + step * k, ph = 2 * kPi * phaseRnd();   // even whole Hz
            const std::complex<double> rot = std::polar(1.0, 2 * kPi * f / kFs);
            std::complex<double> cur = std::polar(amp, ph);
            std::complex<double>* t = &labTab[(size_t)(k / kLabelTones) * kLabelPeriod];
            for (int i = 0; i < kLabelPeriod; i++) { t[i] += cur; cur *= rot; }
        }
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
        bits.clear(); bitPos = 0; rot = 0; for (double& v : sym) v = 0; dstate = 1; symPhase = 0; phData = 0;
        labT = 0; labGain = labOn ? 1 : 0;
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
        const double wSide = 2 * kPi * kKaalAmSideCarrierHz / kFs, wData = 2 * kPi * kKaalAmDataHz / kFs;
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
                z = 1.0 + m + e + (std::conj(s) + kKaalAmPilotLevel) * std::polar(1.0, phSide)   // the pilot is the side's carrier
                    + kKaalAmDataLevel * dataSample() * std::polar(1.0, phData);
                labGain += 0.001 * ((labOn ? 1.0 : 0.0) - labGain);   // fades in or out over about 20 ms
                const std::complex<double> lab = labelSample();      // always: the label keeps its place in time
                if (labGain > 1e-6) z += labGain * lab;
                phSide = std::remainder(phSide + wSide, 2 * kPi);
                phData = std::remainder(phData + wData, 2 * kPi);
            }
            out.emplace_back((float)(z.real() * kKaalAmOutScale), (float)(z.imag() * kKaalAmOutScale));
        }
    }
};

KaalAmModulator::KaalAmModulator(KaalAmMode mode) : p_(new Impl(mode)) {}
KaalAmModulator::~KaalAmModulator() = default;
void KaalAmModulator::reset() { p_->reset(); }
void KaalAmModulator::setText(const KaalAmText& t) { std::lock_guard<std::mutex> l(p_->textMu); p_->text = t; }
void KaalAmModulator::setLabel(bool on) { p_->labOn = on; }
std::vector<std::string> KaalAmModulator::labelPicture() { return labelRows(); }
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
    bool lockedF = false, stereoF = false, listen = true;
    double pilotDbV = -99;
    Smooth lockQ;
    // the station text: moved to 0 Hz, low-passed and taken every 10th sample (4800 Hz, 8 a symbol), matched filter, symbol timing from the
    // strongest of the 8 phases of the differential product, then the frame search
    static constexpr int kDec = 10, kSpsD = kSps / kDec, kDecTaps = 481;   // 550 Hz, stop by 800 Hz: the stereo side's edge lands at +800 Hz
    std::vector<double> hDec = kaiserLowpass(550, kDecTaps, 8.0), hMf = rrc(kSpsD, kSpan);
    std::vector<std::complex<double>> decBuf = std::vector<std::complex<double>>(2 * kDecTaps), mfBuf = std::vector<std::complex<double>>(2 * (size_t)kSpsD * kSpan + 2), hist = std::vector<std::complex<double>>(kSpsD);
    size_t decPos = 0, mfPos = 0;
    int decCount = 0, dPhase = 0;
    double phData = 0, phEnergy[kSpsD] = {}, mfPow = 0;
    uint32_t shift = 0;
    int frameBits = -1;   // -1: looking for the sync word; else bits of the frame body gathered
    std::vector<uint8_t> body;
    uint8_t cur = 0;
    mutable std::mutex textMu;
    KaalAmText text;
    uint64_t frames = 0;
    void textBit(int bit) {
        if (frameBits < 0) {
            shift = (shift << 1) | (uint32_t)bit;
            if (std::bitset<32>(shift ^ kSync).count() <= 2) { frameBits = 0; body.clear(); cur = 0; }
            return;
        }
        cur = (uint8_t)((cur << 1) | bit);
        if (++frameBits % 8) return;
        body.push_back(cur); cur = 0;
        if (body.size() >= 2 && (body[1] > 64 || body[0] < kTypeName || body[0] > kTypeClock)) { frameBits = -1; shift = 0; return; }
        if (body.size() < 2 || body.size() < (size_t)body[1] + 4) return;
        frameBits = -1; shift = 0;
        const uint16_t c = (uint16_t)((body[body.size() - 2] << 8) | body.back());
        if (crc16(body.data(), body.size() - 2) != c) return;
        const std::string v(body.begin() + 2, body.end() - 2);
        std::lock_guard<std::mutex> l(textMu);
        if (body[0] == kTypeName) text.stationName = v;
        else if (body[0] == kTypeCall) text.callsign = v;
        else if (body[0] == kTypeNow) text.nowPlaying = v;
        else if (v.size() == 4) text.utc = (uint32_t)(uint8_t)v[0] << 24 | (uint32_t)(uint8_t)v[1] << 16 | (uint32_t)(uint8_t)v[2] << 8 | (uint8_t)v[3];
        frames++;
    }
    void textSample(const std::complex<double>& y) {
        const std::complex<double> x = y * std::polar(1.0, phData);
        phData = std::remainder(phData - 2 * kPi * kKaalAmDataHz / kFs, 2 * kPi);
        decBuf[decPos] = decBuf[decPos + kDecTaps] = x;
        decPos = (decPos + 1) % kDecTaps;
        if (++decCount < kDec) return;
        decCount = 0;
        std::complex<double> d = 0;
        const std::complex<double>* w = decBuf.data() + decPos;
        for (int k = 0; k < kDecTaps; k++) d += hDec[(size_t)k] * w[k];
        const size_t L = (size_t)kSpsD * kSpan + 1;
        mfBuf[mfPos] = mfBuf[mfPos + L] = d;
        mfPos = (mfPos + 1) % L;
        std::complex<double> m = 0;
        const std::complex<double>* u = mfBuf.data() + mfPos;
        for (size_t k = 0; k < L; k++) m += hMf[k] * u[k];
        // the differential product with the sample one symbol back; the right phase is where it is largest
        const std::complex<double> dd = m * std::conj(hist[(size_t)dPhase]);
        hist[(size_t)dPhase] = m;
        // scaled by the running power, so a loud start (before the amplitude settles) cannot hold the choice for seconds
        mfPow = 0.999 * mfPow + 0.001 * std::norm(m);
        phEnergy[dPhase] = 0.995 * phEnergy[dPhase] + std::fabs(dd.real()) / (mfPow + 1e-30);
        int best = 0;
        for (int k = 1; k < kSpsD; k++) if (phEnergy[k] > phEnergy[best]) best = k;
        if (dPhase == best) textBit(dd.real() < 0 ? 1 : 0);
        dPhase = (dPhase + 1) % kSpsD;
    }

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
        std::fill(decBuf.begin(), decBuf.end(), 0.0); std::fill(mfBuf.begin(), mfBuf.end(), 0.0); std::fill(hist.begin(), hist.end(), 0.0);
        decPos = mfPos = 0; decCount = dPhase = 0; phData = 0; mfPow = 0; for (double& e : phEnergy) e = 0; shift = 0; frameBits = -1;
        { std::lock_guard<std::mutex> l(textMu); text = KaalAmText(); frames = 0; }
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
            const std::complex<double> ys = y * std::polar(1.0, phSide);
            phSide = std::remainder(phSide + wSide, 2 * kPi);
            pil += 0.0005 * (ys - pil);
            const std::complex<double> pu = std::abs(pil) > 1e-12 ? std::conj(pil) / std::abs(pil) : std::complex<double>(1, 0);
            const std::complex<double>* ws = lineSide.push(ys * pu);
            textSample(y);   // always, and not scaled: its timing must not skip samples, the decisions need no level, and the CRC keeps out what it hears before the lock
            const double pr = pilP.run(std::norm(pil)) / (A * A);
            pilotDbV = (float)(10 * std::log10(pr + 1e-12));
            stereoF = lockedF && pilotDbV > -42;
            if (!listen) continue;
            double env = 0;
            std::complex<double> lp = 0, ext = 0;
            for (int k = 0; k < kTaps; k++) { const size_t j = (size_t)(kTaps - 1 - k); lp += hM[j] * wy[k]; ext += hExt[j] * wy[k]; }
            env = std::abs(lp);
            const double M = (env / A - 1) + 2 * ext.real() / A;
            // S: the pilot moved to 0 Hz and its phase taken out (it is the side's carrier), the band on the negative side, twice the real part of its conjugate
            std::complex<double> s = 0;
            for (int k = 0; k < kTaps; k++) s += hSide[(size_t)(kTaps - 1 - k)] * ws[k];
            const double S = 2 * std::conj(s).real() / A;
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
void KaalAmDemodulator::setListen(bool on) { p_->listen = on; }
KaalAmText KaalAmDemodulator::text() const { std::lock_guard<std::mutex> l(p_->textMu); return p_->text; }
uint64_t KaalAmDemodulator::textFrames() const { std::lock_guard<std::mutex> l(p_->textMu); return p_->frames; }

}  // namespace kaalapp
