// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// KAAL-AM and plain USB: the broadcast processing, the modulator and the KAAL receiver's demodulator (layout in kaal_am.h).
#include "kaal_am.h"
#include "dect2/dsp/fftutil.h"
#include "kavl/kavl_common.h"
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

// slow, gated level control (the "AGC" of a broadcast chain): it only learns from programme near the target (never from fades or
// silence), moves at most a few dB, falls faster than it rises, and never rides the music's own dynamics
struct Agc {
    Smooth pw;
    double target = 0.2, g = 1, lo = 0.5, hi = 2, up = 0, down = 0, gate = 0.1;
    void set(double t, double loDb, double hiDb, double upTau, double downTau, double gateDb) {
        target = t; lo = std::pow(10.0, loDb / 20); hi = std::pow(10.0, hiDb / 20);
        up = 1 - std::exp(-1.0 / (upTau * kFs)); down = 1 - std::exp(-1.0 / (downTau * kFs)); gate = std::pow(10.0, gateDb / 20);
        pw.set(0.4); pw.y = t * t; g = 1;
    }
    double gain(double side) {
        const double r = std::sqrt(pw.run(side * side) + 1e-12);
        if (r * g > target * gate) {   // gated: quiet passages and silence keep the gain they had
            const double want = std::max(lo, std::min(hi, target / r));
            g += (want < g ? down : up) * (want - g);
        }
        return g;
    }
};

// band compressor with a limit: ratio above thr, and no more than lim dB above it; fast attack, slow release, so a band is held
// before the final limiter ever has to duck the whole programme
struct Band {
    Smooth pw;
    double thr = 0.1, slope = 0, limit = 10, ceil = 1e9, g = 1, att = 0, rel = 0;
    void set(double thrDb, double ratio, double limDb, double attS, double relS, double rmsS) {
        thr = std::pow(10.0, thrDb / 20); slope = 1 / ratio - 1; limit = std::pow(10.0, limDb / 20);
        att = 1 - std::exp(-1.0 / (attS * kFs)); rel = 1 - std::exp(-1.0 / (relS * kFs)); pw.set(rmsS); g = 1;
    }
    double gain(double side) {
        const double r = std::sqrt(pw.run(side * side) + 1e-12);
        double want = r > thr ? std::pow(r / thr, slope) : 1.0;
        if (r * want > thr * limit) want = thr * limit / r;
        if (r * want > ceil) want = ceil / r;   // the band's own ceiling: its peaks leave the final limiter room
        g += (want < g ? att : rel) * (want - g);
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

// a complex FIR of its own length (shorter than kTaps where a wider slope will do)
std::vector<std::complex<double>> complexBandN(double lo, double hi, int n) {
    const std::vector<double> lp = kaiserLowpass((hi - lo) / 2, n, 8.0);
    const double c = (lo + hi) / 2, m = (n - 1) / 2.0;
    std::vector<std::complex<double>> h(lp.size());
    for (size_t i = 0; i < lp.size(); i++) h[i] = lp[i] * std::polar(1.0, 2 * kPi * c / kFs * ((double)i - m));
    return h;
}
struct CFir {
    std::vector<std::complex<double>> h, buf;
    size_t pos = 0;
    explicit CFir(std::vector<std::complex<double>> taps) : h(std::move(taps)), buf(2 * h.size()) {}
    std::complex<double> run(std::complex<double> x) {
        const size_t n = h.size();
        buf[pos] = buf[pos + n] = x;
        pos = (pos + 1) % n;
        const std::complex<double>* w = buf.data() + pos;   // oldest first
        double re = 0, im = 0;
        for (size_t k = 0; k < n; k++) {
            const std::complex<double> a = h[n - 1 - k], b = w[k];
            re += a.real() * b.real() - a.imag() * b.imag();
            im += a.real() * b.imag() + a.imag() * b.real();
        }
        return {re, im};
    }
    void clear() { std::fill(buf.begin(), buf.end(), std::complex<double>(0)); pos = 0; }
};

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

}  // namespace

// ---------------------------------------------------------------- USB's own sound
// Plain USB for listening with any receiver, SDR++ first: flat from 45 Hz to 11.75 kHz, no added warmth or harmonics, gentle level control in three bands, and
// a limiter that holds the peaks of the sent signal itself (a sideband's envelope, which the sound's own peaks say little about), so it goes out as strong
// as it can. SDR++'s volume control pumps music and turns the hiss up in quiet moments. It only looks at how strong everything is together, so a 12 Hz tone,
// far too low to hear, fills up what the music leaves: the level it sees hardly moves. What still moves is undone in advance in part (all of it would sound
// wrong on other receivers), unless the listeners have turned the control down themselves (`clean`: SDR++'s AGC sliders at 1). A USB receiver's filter begins at the carrier with a soft edge, SDR++'s 6 dB down there: the opposite goes into the sound.
class UsbChain {
public:
    UsbChain() : fft(kN), H(kN), win(kN), hist(2 * kN) { design(); reset(); }
    void reset() {
        hp[0] = hp[1] = Biquad::highpass(35, 0.7071);
        lo1 = lo2 = Biquad::lowpass(200, 0.7071); rl1 = rl2 = Biquad::highpass(200, 0.7071);
        md1 = md2 = Biquad::lowpass(2500, 0.7071); hi1 = hi2 = Biquad::highpass(2500, 0.7071);
        agc.set(0.16, -10, 12, 8.0, 2.0, -20);
        loudSet = -1;
        std::fill(del.begin(), del.end(), 0.0); delPos = 0;
        std::fill(hist.begin(), hist.end(), 0.f); fill = 0;
        ready.assign(kHop, dect2::cf32(0, 0));
        level = 0.3; lg = 0; power = tone = turn = 0;
        minQ.clear(); t = 0; rel = 1; std::fill(avg.begin(), avg.end(), 1.0); avgSum = kLook; avgPos = 0;
        std::fill(late.begin(), late.end(), dect2::cf32(0, 0)); latePos = 0;
    }
    void process(const float* lr, size_t frames, std::vector<dect2::cf32>& out, float loudness, bool clean, std::vector<float>& m) {
        counterTo = clean ? 0 : 0.2; liftTo = clean ? 1.122 : 1;   // without the counter's swings there is room for 1 dB more
        setLoudness(std::max(0.f, std::min(1.f, loudness)));
        for (size_t i = 0; i < frames; i++) {
            const double x = sound(0.5 * ((double)lr[2 * i] + lr[2 * i + 1]));
            m[i] = (float)x;
            hist[kN - kHop + fill] = (float)x;
            const dect2::cf32 z = ready[fill];
            if (++fill == kHop) block();
            out.push_back(limited(countered(z)));
        }
    }
private:
    static constexpr int kN = 8192, kHop = 4096, kTapsU = kN - kHop + 1;
    static constexpr int kBandLook = 240;                 // 5 ms, as above
    static constexpr int kLook = 240;
    static constexpr double kPeak = 0.92;                 // of full scale: the resampler to the link's rate overshoots a little
    dect2::Fft fft;
    std::vector<dect2::cf32> H, win, ready;
    std::vector<float> hist;
    size_t fill = 0;
    Biquad hp[2], lo1, lo2, rl1, rl2, md1, md2, hi1, hi2;
    Agc agc;
    Band cLo, cMid, cHi;
    double makeup = 1, loudSet = -1;
    std::vector<double> del = std::vector<double>(4 * kBandLook, 0.0);
    double bands = 0;
    size_t delPos = 0;
    std::deque<std::pair<uint64_t, double>> minQ;
    uint64_t t = 0;
    double rel = 1, avgSum = kLook;
    std::vector<double> avg = std::vector<double>(kLook, 1.0);
    size_t avgPos = 0, latePos = 0;
    std::vector<dect2::cf32> late = std::vector<dect2::cf32>(kLook * 3 / 2, dect2::cf32(0, 0));

    // what SDR++'s channel filter (12 kHz wide: a Nuttall-windowed sinc, 6 dB down at its edge) leaves of a tone `off` Hz inside the edge
    static double edge(double off) {
        constexpr int n = 152; constexpr double fs = 24000, fc = 6000;
        double s = 0, dc = 0;
        for (int i = 0; i < n; i++) {
            const double x = i - n / 2.0 + 0.5, a = 2 * kPi * (i + 0.5) / n;
            const double w = 0.355768 - 0.487396 * std::cos(a) + 0.144232 * std::cos(2 * a) - 0.012604 * std::cos(3 * a);
            const double h = w * std::sin(2 * kPi * fc / fs * x) / (kPi * x);
            dc += h; s += h * std::cos(2 * kPi * (fc - off) / fs * x);
        }
        return s / dc;
    }
    void design() {
        constexpr int big = 32768;
        dect2::Fft f(big);
        std::vector<dect2::cf32> d(big, dect2::cf32(0, 0));
        for (int k = 1; k < big / 2; k++) {
            const double hz = (double)k * kFs / big;
            if (hz < kKaalUsbLoHz || hz > kKaalUsbHiHz) continue;
            const double in = std::min(hz, 12000 - hz);
            d[(size_t)k] = (float)(2.0 * (in < 1200 ? std::min(2.0, 1 / std::max(0.4, edge(in))) : 1.0));
        }
        f.inverse(d.data());
        auto i0 = [](double x) { double s = 1, u = 1; for (int k = 1; k < 30; k++) { u *= (x / 2) / k; s += u * u; } return s; };
        std::fill(H.begin(), H.end(), dect2::cf32(0, 0));
        const int mid = (kTapsU - 1) / 2;
        for (int i = 0; i < kTapsU; i++) {
            const double r = (double)(i - mid) / mid;
            H[(size_t)i] = d[(size_t)((i - mid + big) % big)] * (float)(i0(6.0 * std::sqrt(std::max(0.0, 1 - r * r))) / i0(6.0) / big);
        }
        fft.forward(H.data());
    }
    void block() {
        for (int i = 0; i < kN; i++) win[(size_t)i] = dect2::cf32(hist[(size_t)i], 0);
        fft.forward(win.data());
        for (int i = 0; i < kN; i++) win[(size_t)i] *= H[(size_t)i];
        fft.inverse(win.data());
        for (int i = 0; i < kHop; i++) ready[(size_t)i] = win[(size_t)(kN - kHop + i)] * (1.f / kN);
        std::copy(hist.begin() + kHop, hist.begin() + kN, hist.begin());
        fill = 0;
    }
    void setLoudness(double L) {
        if (L == loudSet) return;
        const bool first = loudSet < 0;
        loudSet = L;
        const double gl = cLo.g, gm = cMid.g, gh = cHi.g, push = std::max(0.0, 2 * L - 1), thr = -19 - 6 * L, ratio = 1 + 0.8 * push, lim = 18 - 10 * push;   // the bands only work above the middle: measured on what SDR++ plays, they cost clearness
        cLo.set(thr, ratio, lim, 0.005, 0.50, 0.025);
        cMid.set(thr, ratio, lim, 0.003, 0.35, 0.010);
        cHi.set(thr - 8, ratio, lim, 0.0015, 0.25, 0.005);
        if (!first) { cLo.g = gl; cMid.g = gm; cHi.g = gh; }
        makeup = std::pow(10.0, (-4 + 6 * L + 3 * push) / 20);
    }
    double sound(double x) {
        x = hp[1].run(hp[0].run(x));
        x *= agc.gain(x);
        const double lo = lo2.run(lo1.run(x)), rest = rl2.run(rl1.run(x)), mid = md2.run(md1.run(rest)), hi = hi2.run(hi1.run(rest));
        const double gl = cLo.gain(lo), gm = cMid.gain(mid), gh = cHi.gain(hi);
        double* d = &del[4 * delPos];
        bands += ((loudSet > 0.5 ? 1 : 0) - bands) * (1 / (0.02 * kFs));   // even at rest the split itself costs clearness: past it below the middle
        const double y = bands * (gl * d[0] + gm * d[1] + gh * d[2]) + (1 - bands) * d[3];
        d[0] = lo; d[1] = mid; d[2] = hi; d[3] = x;
        delPos = (delPos + 1) % kBandLook;
        return y * makeup;
    }
    // SDR++'s volume control run backwards. It divides by a level that follows the size of the sound (up in 20 ms, down in 200 ms); the same level is worked
    // out here, as the mean over every phase the receiver may have, and half of its movement (in dB) is multiplied in; what is slower than 3 s is left out.
    double level = 0.3, lg = 0, counter = 0.5, counterTo = 0.5, lift = 1, liftTo = 1;
    dect2::cf32 countered(dect2::cf32 z) {
        constexpr double kGlide = 1 / (0.3 * kFs);   // changed while sending: no jump
        counter += (counterTo - counter) * kGlide; lift += (liftTo - lift) * kGlide;
        const double g = std::exp(counter * lg) * lift, e = std::abs(z) * g;
        double over = 0;
        if (e > level) { const double c = std::acos(level / e); over = 2 / kPi * (e * std::sin(c) - level * c); }
        const double under = over - (2 / kPi * e - level), was = level;
        level = std::max(1e-3, level + (50 * over - 5 * under) / kFs);
        lg += std::log(level / was) - lg / (3 * kFs);
        z *= (float)g;
        const double p = std::norm(z);
        power += (p - power) * (1 / (0.03 * kFs));
        tone += (std::sqrt(std::max(0.0, kHold * kHold - power)) - tone) * (1 / (0.01 * kFs));
        turn += 2 * kPi * kToneHz / kFs;
        if (turn > 2 * kPi) turn -= 2 * kPi;
        return z + dect2::cf32((float)(tone * std::cos(turn)), (float)(tone * std::sin(turn)));
    }
    static constexpr double kHold = 0.35, kToneHz = 12;   // the level held, of full scale
    double power = 0, tone = 0, turn = 0;
    dect2::cf32 limited(dect2::cf32 z) {
        const double a = std::abs(z), want = a > kPeak ? kPeak / a : 1.0;
        while (!minQ.empty() && minQ.back().second >= want) minQ.pop_back();
        minQ.emplace_back(t, want);
        while (minQ.front().first + 2 * kLook <= t) minQ.pop_front();
        rel = std::min(minQ.front().second, rel + (1 - rel) * (1.0 / (0.3 * kFs)));   // comes back slowly: no flutter on bass notes
        avgSum += rel - avg[avgPos]; avg[avgPos] = rel; avgPos = (avgPos + 1) % kLook;
        t++;
        const dect2::cf32 o = late[latePos] * (float)(avgSum / kLook);
        late[latePos] = z; latePos = (latePos + 1) % late.size();
        return o;
    }
};

// ---------------------------------------------------------------- processing + modulation
struct KaalAmModulator::Impl {
    KaalAmMode mode;
    Biquad hp[2], shLow[2], shHigh[2], exIn, exOut, exRef, lo1[2], lo2[2], hi1[2], hi2[2], mlo1, mlo2, mhi1, mhi2, rh1[2], rh2[2], md1[2], md2[2];
    Agc agc;
    Band cLo, cMid, cHi;
    double makeup = 1;
    // the bands' look-ahead: their gains come from the newest samples and are applied this much later, so a hit is held before it arrives
    static constexpr int kBandLook = 240;   // 5 ms
    std::vector<double> bandDel = std::vector<double>(6 * kBandLook, 0.0);   // lo, mid, hi of L then R
    size_t bandPos = 0;
    std::atomic<float> loudness{kKaalAmLoudnessDefault};
    std::atomic<bool> usbClean{false};
    float loudSet = -1;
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
    std::vector<std::complex<double>> hExt, hSide;
    std::unique_ptr<UsbChain> usb;
    Line<double> lineM, lineS;
    double phSide = 0;
    std::vector<float> lastM, lastS;
    // Digital: the AM part's input waits kKaalAmLeadSec (a ring of stereo frames); the block's place below the carrier
    std::vector<float> lead;
    size_t leadPos = 0;
    double phBlock = 0;   // the lower sideband's oscillator; the upper one is its mirror
    // the block's split: the lower half through hSplit (its slope centred on 0 Hz), the upper half the block less that
    std::vector<std::complex<double>> hSplit = complexBand(-kKaalAmBlockHalfHz - 900, 0);
    // the two band-edge filters of the digital mode, by FFT over a whole piece (sample by sample they took half of real time on a busy machine)
    static kavl::CorrPlan plan(const std::vector<std::complex<double>>& h) { return kavl::CorrPlan(std::vector<kavl::cf>(h.rbegin(), h.rend())); }
    std::unique_ptr<kavl::CorrPlan> planM, planB;
    std::vector<kavl::cf> inM, inB, outM, outB;   // in*: the last kTaps - 1 samples of the piece before, then this piece
    std::vector<double> inS;
    size_t blockTail = 0;                          // samples of the block still inside its filter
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
        if (mode == KaalAmMode::Usb) usb = std::make_unique<UsbChain>();
        if (mode == KaalAmMode::Digital) {
            planM = std::make_unique<kavl::CorrPlan>(plan(std::vector<std::complex<double>>(hM.begin(), hM.end())));
            planB = std::make_unique<kavl::CorrPlan>(plan(hSplit));
        }
        reset();
    }
    void reset() {
        if (usb) usb->reset();
        for (int c = 0; c < 2; c++) {
            hp[c] = Biquad::highpass(28, 0.7071);
            shLow[c] = Biquad::shelf(150, 4.0, true);      // warm: fuller bass
            shHigh[c] = Biquad::shelf(2600, -1.5, false);  // warm: a gentler top
            lo1[c] = lo2[c] = Biquad::lowpass(200, 0.7071);    // Linkwitz-Riley crossovers (see processFrame)
            hi1[c] = hi2[c] = Biquad::highpass(2500, 0.7071);
            rh1[c] = rh2[c] = Biquad::highpass(200, 0.7071);   // the rest above 200 Hz, split again at 2500 Hz
            md1[c] = md2[c] = Biquad::lowpass(2500, 0.7071);
        }
        mlo1 = mlo2 = Biquad::lowpass(200, 0.7071);
        mhi1 = mhi2 = Biquad::highpass(2500, 0.7071);
        exIn = Biquad::bandpass(1500, 3500);
        exOut = Biquad::bandpass(4000, 7000);
        exRef = Biquad::bandpass(4000, 7000);
        exRefPw.set(1.0); exPw.set(1.0);
        agc.set(0.2, -10, 10, 8.0, 2.0, -20);
        loudSet = -1; applyLoudness();
        minQ.clear();
        std::fill(avgBuf.begin(), avgBuf.end(), 1.0); avgSum = kLook; avgPos = 0;
        std::fill(delL.begin(), delL.end(), 0.f); std::fill(delR.begin(), delR.end(), 0.f); delPos = 0;
        std::fill(bandDel.begin(), bandDel.end(), 0.0); bandPos = 0;
        t = 0; lineM.clear(); lineS.clear(); phSide = 0;
        lead.assign(mode == KaalAmMode::Digital ? 2 * (size_t)std::llround(kKaalAmLeadSec * kFs) : 0, 0.f); leadPos = 0; phBlock = 0;
        inM.assign(kTaps - 1, kavl::cf(0)); inB = inM; inS.assign(kTaps - 1, 0.0); blockTail = 0;
        bits.clear(); bitPos = 0; rot = 0; for (double& v : sym) v = 0; dstate = 1; symPhase = 0; phData = 0;
    }

    // the loudness (0 natural .. 1 dense and loud) sets how hard the bands work and the gain after them; the band gains keep running
    void applyLoudness() {
        const float L = std::max(0.f, std::min(1.f, loudness.load()));
        if (L == loudSet) return;
        const bool first = loudSet < 0;
        loudSet = L;
        const double gl = cLo.g, gm = cMid.g, gh = cHi.g;
        const double thr = -16 - 8 * L, ratio = 1.5 + 2.5 * L;
        cLo.set(thr - 2, ratio, 6 - 3 * L, 0.003, 0.60 - 0.25 * L, 0.012);
        cMid.set(thr, ratio, 6 - 3 * L, 0.002, 0.45 - 0.20 * L, 0.008);
        cHi.set(thr - 6, ratio, 6 - 3 * L, 0.001, 0.30 - 0.15 * L, 0.004);
        if (!first) { cLo.g = gl; cMid.g = gm; cHi.g = gh; }
        makeup = std::pow(10.0, (5 + 13 * L) / 20);
        const double room = 1 + 0.3 * L;   // louder: the bands may fill more of the carrier
        cLo.ceil = 0.28 * room / makeup; cMid.ceil = 0.38 * room / makeup; cHi.ceil = 0.21 * room / makeup;   // RMS after the makeup gain
    }
    // one stereo frame of broadcast processing; the result is 1.5 n late (the limiter's lookahead)
    void processFrame(float inL, float inR, double& M, double& S) {
        double x[2] = {hp[0].run(inL), hp[1].run(inR)};
        const double g0 = agc.gain((x[0] + x[1]) / 2);
        for (double& v : x) v *= g0;
        // exciter: harmonics of the 1.5 - 3.5 kHz band rebuilt at 4 - 7 kHz, at a fixed share of what is already there (warm: little)
        const double m0 = (x[0] + x[1]) / 2;
        const double ex = exOut.run(std::tanh(4 * exIn.run(m0)));
        const double ref = exRef.run(m0);
        const double exGain = 0.04 * 2 * std::sqrt(exRefPw.run(ref * ref) / (exPw.run(ex * ex) + 1e-12));
        for (int c = 0; c < 2; c++) x[c] = shHigh[c].run(shLow[c].run(x[c] + ex * std::min(exGain, 4.0)));
        // three bands, the gains from M's bands (the same on both channels: the stereo image holds)
        double lo[2], hi[2], mid[2];
        for (int c = 0; c < 2; c++) {   // Linkwitz-Riley at 200 Hz, then the upper part again at 2500 Hz: each band holds only its own
            // frequencies (the old middle band, x - lo - hi, kept most of the bass, so bass hits ducked the voices) and the three add up flat
            lo[c] = lo2[c].run(lo1[c].run(x[c]));
            const double rest = rh2[c].run(rh1[c].run(x[c]));
            mid[c] = md2[c].run(md1[c].run(rest));
            hi[c] = hi2[c].run(hi1[c].run(rest));
        }
        const double mLo = (lo[0] + lo[1]) / 2, mHi = (hi[0] + hi[1]) / 2, mMid = (mid[0] + mid[1]) / 2;
        const double gl = cLo.gain(mLo), gm = cMid.gain(mMid), gh = cHi.gain(mHi);
        double y[2];
        for (int c = 0; c < 2; c++) {
            double* d = &bandDel[(size_t)(c * 3) * kBandLook];
            const double dl = d[bandPos], dm = d[kBandLook + bandPos], dh = d[2 * kBandLook + bandPos];
            d[bandPos] = lo[c]; d[kBandLook + bandPos] = mid[c]; d[2 * kBandLook + bandPos] = hi[c];
            y[c] = gl * dl + gm * dm + gh * dh;
        }
        bandPos = (bandPos + 1) % kBandLook;
        y[0] *= makeup; y[1] *= makeup;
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

    void process(const float* lr, size_t frames, std::vector<dect2::cf32>& out, const dect2::cf32* block) {
        lastM.resize(frames); lastS.resize(frames);
        out.reserve(out.size() + frames);
        if (usb) { std::fill(lastS.begin(), lastS.end(), 0.f); usb->process(lr, frames, out, loudness.load(), usbClean.load(), lastM); return; }
        applyLoudness();
        const double wSide = 2 * kPi * kKaalAmSideCarrierHz / kFs, wData = 2 * kPi * kKaalAmDataHz / kFs, wBlock = 2 * kPi * kKaalAmSideShiftHz / kFs;
        // the block's level: Generator::renderBaseband has an RMS of about 0.283
        const double gBlock = std::pow(10.0, kKaalAmBlockDb / 20) / 0.283;
        if (mode == KaalAmMode::Digital) {
            constexpr size_t H = kTaps - 1, mid = H / 2;
            inM.resize(H + frames); inS.resize(H + frames);
            for (size_t i = 0; i < frames; i++) {
                double M, S;
                float inL = lr[2 * i], inR = lr[2 * i + 1];
                if (!lead.empty()) {
                    std::swap(inL, lead[leadPos]); std::swap(inR, lead[leadPos + 1]);
                    leadPos = (leadPos + 2) % lead.size();
                }
                processFrame(inL, inR, M, S);
                inM[H + i] = kavl::cf((float)M, 0.f); inS[H + i] = S;
            }
            outM.resize(frames);
            planM->run(inM.data(), (long)frames, outM.data());
            if (block) blockTail = H + frames;
            const bool blk = blockTail > 0;
            if (blk) {
                inB.resize(H + frames);
                if (block) std::copy(block, block + frames, inB.begin() + (std::ptrdiff_t)H);
                else std::fill(inB.begin() + (std::ptrdiff_t)H, inB.end(), kavl::cf(0));
                outB.resize(frames);
                planB->run(inB.data(), (long)frames, outB.data());
            }
            for (size_t i = 0; i < frames; i++) {
                lastM[i] = inM[mid + i].real();
                lastS[i] = (float)inS[mid + i];
                std::complex<double> z = 1.0 + std::max(-0.96, std::min(1.30, (double)outM[i].real()));
                if (blk) {   // the lower half below the carrier, the rest (the block as late as the filter's output, less its lower half) above it
                    const std::complex<double> lo(outB[i]), up = std::complex<double>(inB[mid + i]) - lo, p = std::polar(1.0, phBlock);
                    z += gBlock * (lo * std::conj(p) + up * p);
                }
                phBlock = std::remainder(phBlock + wBlock, 2 * kPi);
                out.emplace_back((float)(z.real() * kKaalAmOutScale), (float)(z.imag() * kKaalAmOutScale));
            }
            inM.erase(inM.begin(), inM.begin() + (std::ptrdiff_t)frames);
            inS.erase(inS.begin(), inS.begin() + (std::ptrdiff_t)frames);
            if (blk) { inB.erase(inB.begin(), inB.begin() + (std::ptrdiff_t)frames); blockTail -= std::min(blockTail, frames); }
            return;
        }
        for (size_t i = 0; i < frames; i++) {
            double M, S;
            const float inL = lr[2 * i], inR = lr[2 * i + 1];
            processFrame(inL, inR, M, S);
            const double* wm = lineM.push(M);
            const double* ws = lineS.push(S);
            lastM[i] = (float)wm[(kTaps - 1) / 2];
            lastS[i] = (float)ws[(kTaps - 1) / 2];
            std::complex<double> z;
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
            phSide = std::remainder(phSide + wSide, 2 * kPi);
            phData = std::remainder(phData + wData, 2 * kPi);
            out.emplace_back((float)(z.real() * kKaalAmOutScale), (float)(z.imag() * kKaalAmOutScale));
        }
    }
};

KaalAmModulator::KaalAmModulator(KaalAmMode mode) : p_(new Impl(mode)) {}
void KaalAmModulator::setLoudness(float l) { p_->loudness = l; }
void KaalAmModulator::setUsbClean(bool on) { p_->usbClean = on; }
KaalAmModulator::~KaalAmModulator() = default;
void KaalAmModulator::reset() { p_->reset(); }
void KaalAmModulator::setText(const KaalAmText& t) { std::lock_guard<std::mutex> l(p_->textMu); p_->text = t; }
void KaalAmModulator::process(const float* lr, size_t frames, std::vector<dect2::cf32>& out, const dect2::cf32* block) { p_->process(lr, frames, out, block); }
const std::vector<float>& KaalAmModulator::lastM() const { return p_->lastM; }
const std::vector<float>& KaalAmModulator::lastS() const { return p_->lastS; }
int KaalAmModulator::delaySamples() { return Impl::kLook * 3 / 2 + 1 + (kTaps - 1) / 2; }   // (Digital: plus kKaalAmLeadSec)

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
    // the block: each sideband moved back to its place around 0 Hz and filtered to its half (255 taps: the AM part is 1.3 kHz past the middle),
    // the upper half turned by the phase between the sides (seen where both carry the block's middle), added, scaled to the generator's level
    bool blockOn = false;
    // phasors for the three fixed shifts (block halves, side pilot, text), advanced by a multiplication each sample and renormalised now and then
    std::complex<double> rotBlk{1, 0}, rotSide{1, 0}, rotData{1, 0};
    int rotN = 0;
    CFir lowF{complexBandN(-kKaalAmBlockHalfHz - 600, 720, 255)}, upF{complexBandN(-720, kKaalAmBlockHalfHz + 600, 255)};
    CFir midLo{complexBandN(-300, 300, 255)}, midUp{complexBandN(-300, 300, 255)};   // the shared middle only, for the phase between the sides
    std::complex<double> seamAcc = 0;
    int seamN = 0;
    bool seamSet = false;
    double seamPh = 0, seamW = 0;
    std::vector<dect2::cf32> blkOut;
    static constexpr double kNoPilotPr = 1.2589254e-10;   // what -99 dB is
    static constexpr double kStereoPr = 6.3095734e-5;     // -42 dB
    double pilotPr = kNoPilotPr;
    Smooth lockQ;
    // the station text: moved to 0 Hz, low-passed and taken every 10th sample (4800 Hz, 8 a symbol), matched filter, symbol timing from the
    // strongest of the 8 phases of the differential product, then the frame search
    static constexpr int kDec = 10, kSpsD = kSps / kDec, kDecTaps = 481;   // 550 Hz, stop by 800 Hz: the stereo side's edge lands at +800 Hz
    std::vector<double> hDec = kaiserLowpass(550, kDecTaps, 8.0), hMf = rrc(kSpsD, kSpan);
    std::vector<std::complex<double>> decBuf = std::vector<std::complex<double>>(2 * kDecTaps), mfBuf = std::vector<std::complex<double>>(2 * (size_t)kSpsD * kSpan + 2), hist = std::vector<std::complex<double>>(kSpsD);
    size_t decPos = 0, mfPos = 0;
    int decCount = 0, dPhase = 0;
    const std::complex<double> stepData = std::polar(1.0, -2 * kPi * kKaalAmDataHz / kFs), stepSide = std::polar(1.0, -2 * kPi * kKaalAmSideCarrierHz / kFs),
                               stepBlk = std::polar(1.0, 2 * kPi * kKaalAmSideShiftHz / kFs);
    double phEnergy[kSpsD] = {}, mfPow = 0;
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
        const std::complex<double> x = y * rotData;
        rotData *= stepData;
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
        line.clear(); lineSide.clear(); lowF.clear(); upF.clear(); midLo.clear(); midUp.clear(); blkOut.clear(); rotBlk = rotSide = rotData = 1; rotN = 0;
        seamAcc = 0; seamN = 0; seamSet = false; seamPh = seamW = 0;
        ph = w = 0; car = pil = 0; prev = 0; diffAcc = 0; blk = 0; coarseN = 0; blkN = 0;
        carLp.set(0.004); amp.set(0.3); pilP.set(0.5); carP.set(0.3); lockQ.set(0.3);
        lockedF = stereoF = false; pilotPr = kNoPilotPr;
        std::fill(decBuf.begin(), decBuf.end(), 0.0); std::fill(mfBuf.begin(), mfBuf.end(), 0.0); std::fill(hist.begin(), hist.end(), 0.0);
        decPos = mfPos = 0; decCount = dPhase = 0; mfPow = 0; for (double& e : phEnergy) e = 0; shift = 0; frameBits = -1;
        { std::lock_guard<std::mutex> l(textMu); text = KaalAmText(); frames = 0; }
    }
    void process(const dect2::cf32* iq, size_t n, std::vector<float>& lr) {
        lr.reserve(lr.size() + 2 * n);
        for (size_t i = 0; i < n; i++) {
            if (++rotN >= 4096) { rotN = 0; rotBlk /= std::abs(rotBlk); rotSide /= std::abs(rotSide); rotData /= std::abs(rotData); }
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
            const double A = std::max(1e-9, amp.run(std::sqrt(std::norm(car))));
            const double q = lockQ.run(std::fabs(err));
            lockedF = q < 0.15 && std::norm(car) > 0.09 * (carP.run(std::norm(x)) + 1e-18);
            // M below 7.45 kHz: the envelope of the double-sided part; above it: the extension (twice its real part)
            const std::complex<double>* wy = line.push(y);
            const std::complex<double> ys = y * rotSide;
            rotSide *= stepSide;
            pil += 0.0005 * (ys - pil);
            const std::complex<double> pu = std::abs(pil) > 1e-12 ? std::conj(pil) / std::abs(pil) : std::complex<double>(1, 0);
            const std::complex<double>* ws = lineSide.push(ys * pu);
            if (blockOn) {
                const std::complex<double> lo = lowF.run(y * rotBlk), up = upF.run(y * std::conj(rotBlk));
                rotBlk *= stepBlk;
                // the phase between the sides: constant but for the two clocks' difference (a slow turn), followed every 10 ms by a small loop
                seamAcc += midUp.run(up) * std::conj(midLo.run(lo));
                if (++seamN == 480) {
                    if (std::abs(seamAcc) > 0) {
                        if (!seamSet) { seamPh = std::arg(seamAcc); seamSet = true; }
                        else {
                            const double e = std::arg(seamAcc * std::polar(1.0, -seamPh));
                            seamW += 0.001 * e;
                            seamPh = std::remainder(seamPh + seamW + 0.04 * e, 2 * kPi);
                        }
                    }
                    seamAcc = 0; seamN = 0;
                }
                std::complex<double> b = lo + up * std::polar(1.0, -seamPh);
                b *= 0.283 / std::pow(10.0, kKaalAmBlockDb / 20) / A;
                blkOut.emplace_back((float)b.real(), (float)b.imag());
            }
            textSample(y);   // always, and not scaled: its timing must not skip samples, the decisions need no level, and the CRC keeps out what it hears before the lock
            const double pr = pilP.run(std::norm(pil)) / (A * A);
            pilotPr = pr;
            stereoF = lockedF && pr + 1e-12 > kStereoPr;
            if (!listen) continue;
            double env = 0;
            std::complex<double> lp = 0;
            for (int k = 0; k < kTaps; k++) lp += hM[(size_t)(kTaps - 1 - k)] * wy[k];
            env = std::abs(lp);
            const double M = env / A - 1;   // the AM part only: the sidebands above 8.4 kHz are digital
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
float KaalAmDemodulator::pilotDb() const { return (float)(10 * std::log10(p_->pilotPr + 1e-12)); }
void KaalAmDemodulator::setListen(bool on) { p_->listen = on; }
void KaalAmDemodulator::setBlock(bool on) { p_->blockOn = on; if (!on) p_->blkOut.clear(); }
void KaalAmDemodulator::takeBlock(std::vector<dect2::cf32>& out) { out.insert(out.end(), p_->blkOut.begin(), p_->blkOut.end()); p_->blkOut.clear(); }
double KaalAmDemodulator::sidePhase() const { return p_->seamPh; }
KaalAmText KaalAmDemodulator::text() const { std::lock_guard<std::mutex> l(p_->textMu); return p_->text; }
uint64_t KaalAmDemodulator::textFrames() const { std::lock_guard<std::mutex> l(p_->textMu); return p_->frames; }

}  // namespace kaalapp
