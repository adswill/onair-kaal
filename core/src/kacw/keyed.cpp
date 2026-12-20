// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KACW receiver for Morse and Ear: mix to the tone(s), 10 ms boxcar (nulls on a 200 Hz spacing), power at 1 kHz, smoothing,
// a two-cluster threshold over the last 6 s, debounce, then dot/dash and gap classification. ToneFinder: averaged FFT peaks.
#include "dect2/kacw/kacw.h"
#include "internal.h"
#include <algorithm>
#include <deque>

namespace dect2::kacw {
using namespace detail;

namespace {
constexpr int kBlk = 48;          // samples per 1 ms step
constexpr int kBox = 10;          // steps in the boxcar: 10 ms
constexpr int kRing = 6000;       // 6 s of 1 kHz history
constexpr double kFadeFrac = 0.4; // the on/off threshold is at most this share of the recent peak, so a faded blip still counts
constexpr double kEnvDecay = 0.9983;  // per ms: the recent peak falls with a 0.6 s time constant

struct Mixer {
    double hz = 0;
    std::complex<double> rot{1, 0}, step{1, 0}, acc{0, 0}, blk[kBox] = {};
    int n = 0, bi = 0;
    void set(double f) { hz = f; step = std::polar(1.0, -2 * kPi * f / kFs); }
    // returns true when a 1 ms step is complete; p is the boxcar power
    bool push(cf x, double& p) {
        acc += std::complex<double>(x.real(), x.imag()) * rot;
        rot *= step;
        if (++n < kBlk) return false;
        n = 0;
        rot /= std::abs(rot);
        blk[bi] = acc; acc = 0;
        bi = (bi + 1) % kBox;
        std::complex<double> s = 0;
        for (int i = 0; i < kBox; i++) s += blk[i];
        s /= (double)(kBlk * kBox);
        p = std::norm(s);
        return true;
    }
};
}  // namespace

struct KeyedRx::Impl {
    KeyedConfig c;
    Mixer mL, mH;
    double pl = 0, ph = 0;
    long n = 0;                          // 1 kHz steps so far
    std::vector<float> sm, rl, rh;       // rings: smoothed on/off statistic, power at the low and at the high tone
    double fl = 1, fh = 1;               // noise floor (mean noise power) at each tone, from the quiet part of the last 6 s
    double nzMean = 0, sigMean = 0, thr = 0, ceil = 0, env = 0;   // env: slowly falling peak of the statistic, follows fades
    bool gate = false, ready = false;
    int state = 0, opp = 0;
    long tStart = 0;
    bool spaceDone = true;
    std::string pat, txt;
    size_t taken = 0;
    std::deque<double> onRuns;
    double unitMs, dotMs;

    explicit Impl(const KeyedConfig& k) : c(k) {
        sm.assign(kRing, 0); rl.assign(kRing, 0); rh.assign(kRing, 0);
        mL.set(c.lowHz); mH.set(c.highHz);
        unitMs = dotMs = 1200.0 / c.key.wpm;
    }
    double unit() const { return unitMs; }
    double thrNow() const { return std::max(ceil, std::min(thr, kFadeFrac * env)); }
    int smoothLen() const { return std::max(3, (int)(0.4 * unit())); }
    double noiseMean() const { return c.ear ? 2.0 : 1.0; }   // of the on/off statistic: each tone's power in units of its own noise floor, summed
    double stat(double l, double h) const { return l / fl + (c.ear ? h / fh : 0.0); }

    // Noise floor of one tone: the 10 % point of its power, scaled to the mean of an exponential (noise alone). q = share of that lowest tenth which is noise only.
    static double floorOf(const std::vector<float>& ring, long n, double q) {
        const int cnt = (int)std::min<long>(n, kRing);
        std::vector<float> r(ring.begin(), ring.begin() + (n < kRing ? cnt : kRing));
        const size_t k = (size_t)(0.1 * (cnt - 1));
        std::nth_element(r.begin(), r.begin() + k, r.end());
        return std::max(1e-30, (double)r[k] / std::max(-std::log(1 - q), 1e-3));
    }

    void stats() {
        const int cnt = (int)std::min<long>(n, kRing);
        const int M = smoothLen();
        const double N = noiseMean();
        std::vector<float> v(cnt);
        double q = 0.1, t = 0, lo = 0, hi = 0;
        for (int pass = 0; pass < 2; pass++) {
            fl = floorOf(rl, n, q);
            fh = c.ear ? floorOf(rh, n, q) : 1.0;
            // chronological, causal moving average of the on/off statistic with the new floors
            double s = 0;
            for (int k = 0; k < cnt; k++) {
                const long j = n - cnt + k;
                s += stat(rl[j % kRing], rh[j % kRing]);
                if (k >= M) { const long o = j - M; s -= stat(rl[o % kRing], rh[o % kRing]); }
                v[k] = (float)(s / std::min(k + 1, M));
                sm[j % kRing] = v[k];
            }
            std::vector<float> o(v);
            std::sort(o.begin(), o.end());
            lo = o[(size_t)(0.25 * (cnt - 1))]; hi = o[(size_t)(0.95 * (cnt - 1))];
            if (hi <= lo) { gate = false; return; }
            t = 0.5 * (lo + hi);
            for (int it = 0; it < 8; it++) {
                double sl = 0, sh = 0; int nl = 0, nh = 0;
                for (float x : o) { if (x < t) { sl += x; nl++; } else { sh += x; nh++; } }
                if (!nl || !nh) break;
                lo = sl / nl; hi = sh / nh; t = 0.5 * (lo + hi);
            }
            size_t below = 0;
            for (float x : o) if (x < t) below++;
            q = std::min(0.9, 0.1 / std::max(0.2, (double)below / cnt));
        }
        // noise alone must never key: the threshold stays above what a smoothed noise statistic reaches
        const double neff = (M + kBox - 1.0) / kBox;
        ceil = N + 5.0 * std::sqrt(N / neff);
        nzMean = lo; sigMean = hi; thr = std::max(t, ceil);
        gate = nzMean > 0 && sigMean > 5 * nzMean && sigMean > ceil;
        if (!gate) pat.clear();
    }

    void emitLetter() {
        if (pat.empty()) return;
        char ch = c.ear ? fromEar(pat) : fromMorse(pat);
        txt += ch ? ch : '~';
        pat.clear();
        spaceDone = false;
    }
    void endOn(long a, long b) {
        // the threshold may have moved since the blip began (noise before the first blip kept the old one low): cut the edges that are below it now
        while (a < b && sm[a % kRing] <= thrNow()) a++;
        while (b > a && sm[(b - 1) % kRing] <= thrNow()) b--;
        if (b - a < std::max(2, (int)(0.3 * unit()))) return;
        if (!gate) {   // the first blips come before the statistics know a signal: keep one that is far above any noise
            double s = 0;
            for (long i = a; i < b; i++) s += sm[i % kRing];
            if (s / (b - a) < 3 * ceil) return;
        }
        const double len = (double)(b - a);
        if (c.autoSpeed) {
            onRuns.push_back(len);
            if (onRuns.size() > 48) onRuns.pop_front();
            std::vector<double> s(onRuns.begin(), onRuns.end());
            std::sort(s.begin(), s.end());
            double dot = s[(size_t)(0.25 * (s.size() - 1))];
            const double dash = s[(size_t)(0.85 * (s.size() - 1))];
            if (s.back() < 1.8 * s.front()) dot = s[s.size() / 2];
            if (onRuns.size() >= 6) {
                const double u = dash > 2 * dot ? 0.5 * (dash - dot) : dot;   // dash - dot is two units whatever the edge blur takes off
                unitMs = std::max(10.0, std::min(400.0, 0.7 * unitMs + 0.3 * u));
                dotMs = std::max(5.0, std::min(400.0, 0.7 * dotMs + 0.3 * dot));
            }
        }
        const bool dash = len > (c.autoSpeed ? dotMs + unit() : 2.0 * unit());
        char ch;
        if (c.ear) {
            // pitch: the energies at both tones over the middle of the blip, each against its own noise floor (independent of the on/off threshold)
            double el = 0, eh = 0;
            const long m = (long)(0.2 * len);
            for (long i = a + m; i < b - m || i == a + m; i++) { el += rl[i % kRing] / fl; eh += rh[i % kRing] / fh; }
            const bool high = eh > el;
            ch = dash ? (high ? 'T' : 'D') : (high ? 't' : 'd');
        } else ch = dash ? '-' : '.';
        pat += ch;
        spaceDone = true;   // text may follow: a space only after a new letter
    }
    void gaps_live() {
        if (state != 0 || pat.empty()) return;
        const double off = (double)(n - tStart);
        const double lb = 2.0 * unit();
        double wb = 5.0 * unit();
        if (!c.autoSpeed && c.key.farnsworth > 0) { const Gaps g = kacw::gaps(c.key); wb = 0.5 * (g.letter + g.word) * 1000.0; }
        if (off >= lb) emitLetter();
        (void)wb;
    }
    void spaceCheck() {
        if (state != 0 || !pat.empty() || spaceDone || txt.empty() || txt.back() == ' ') return;
        double wb = 5.0 * unit();
        if (!c.autoSpeed && c.key.farnsworth > 0) { const Gaps g = kacw::gaps(c.key); wb = 0.5 * (g.letter + g.word) * 1000.0; }
        if ((double)(n - tStart) >= wb) { txt += ' '; spaceDone = true; }
    }

    void step() {   // one 1 ms step: pl, ph are new
        const long i = n % kRing;
        rl[i] = (float)pl; rh[i] = (float)ph;
        const int M = smoothLen();
        double s = 0; int m = 0;
        for (int k = 0; k < M && k <= n; k++) { s += stat(rl[(n - k) % kRing], rh[(n - k) % kRing]); m++; }
        sm[i] = (float)(s / m);
        n++;
        if (n >= 300 && n % 100 == 0) { stats(); if (!ready) { ready = true; state = 0; tStart = n; } }
        if (!ready) return;
        env = std::max((double)sm[i], env * kEnvDecay);
        const int b = sm[i] > thrNow() ? 1 : 0;
        const int minLen = std::max(2, (int)(0.3 * unit()));
        if (b == state) opp = 0;
        else if (++opp >= minLen) {
            const long tf = n - opp;
            if (state == 1) endOn(tStart, tf);
            state = b; tStart = tf; opp = 0;
        }
        gaps_live();
        spaceCheck();
    }
};

KeyedRx::KeyedRx(const KeyedConfig& c) : p_(new Impl(c)) {}
KeyedRx::~KeyedRx() = default;
void KeyedRx::tune(double lo, double hi) { p_->c.lowHz = lo; p_->c.highHz = hi; p_->mL.set(lo); p_->mH.set(hi); }
void KeyedRx::push(const cf* x, size_t n) {
    Impl& s = *p_;
    for (size_t i = 0; i < n; i++) {
        double a, b = 0;
        const bool d1 = s.mL.push(x[i], a);
        const bool d2 = s.c.ear ? s.mH.push(x[i], b) : d1;
        if (d1) { s.pl = a; s.ph = b; s.step(); }
        (void)d2;
    }
}
void KeyedRx::flush() {
    Impl& s = *p_;
    if (s.state == 1) { s.endOn(s.tStart, s.n); s.state = 0; s.tStart = s.n; }
    s.emitLetter();
}
std::string KeyedRx::text() const { return p_->txt; }
std::string KeyedRx::take() { std::string r = p_->txt.substr(p_->taken); p_->taken = p_->txt.size(); return r; }
double KeyedRx::wpm() const { return 1200.0 / p_->unitMs; }
bool KeyedRx::signal() const { return p_->gate; }
double KeyedRx::snrDb() const {
    const Impl& s = *p_;
    if (!s.gate) return 0;
    const double sg = s.sigMean - s.noiseMean();   // signal power over the noise in the 100 Hz boxcar
    if (sg <= 0) return 0;
    return 10 * std::log10(sg * (kFs / (kBlk * kBox)) / 2500.0);
}

// ---- ToneFinder ----
struct ToneFinder::Impl {
    static constexpr int N = 4096;
    Fft f{N};
    std::vector<float> win;
    std::vector<cf> buf, acc;
    std::vector<double> psd;
    int fill = 0;
    bool init = false;
    Impl() : win(N), psd(N, 0.0) {
        for (int i = 0; i < N; i++) win[i] = (float)(0.5 - 0.5 * std::cos(2 * kPi * i / N));
        buf.reserve(N);
    }
    void frame() {
        std::vector<cf> t(N);
        for (int i = 0; i < N; i++) t[i] = buf[i] * win[i];
        f.forward(t.data());
        const double a = init ? 1.0 / 70 : 1.0;
        for (int i = 0; i < N; i++) psd[i] += a * (std::norm(t[i]) - psd[i]);
        init = true;
    }
};
ToneFinder::ToneFinder() : p_(new Impl) {}
ToneFinder::~ToneFinder() = default;
void ToneFinder::reset() { p_->buf.clear(); p_->init = false; std::fill(p_->psd.begin(), p_->psd.end(), 0.0); }
void ToneFinder::push(const cf* x, size_t n) {
    Impl& s = *p_;
    for (size_t i = 0; i < n; i++) {
        s.buf.push_back(x[i]);
        if ((int)s.buf.size() == Impl::N) { s.frame(); s.buf.erase(s.buf.begin(), s.buf.begin() + Impl::N / 2); }
    }
}
std::vector<Peak> ToneFinder::peaks(int most) const {
    const Impl& s = *p_;
    const int N = Impl::N;
    std::vector<Peak> out;
    if (!s.init) return out;
    std::vector<double> sorted(s.psd.begin(), s.psd.end());
    std::nth_element(sorted.begin(), sorted.begin() + N / 2, sorted.end());
    const double med = std::max(sorted[N / 2], 1e-30);
    const int k0 = (int)(kMinHz * N / kFs), k1 = (int)(kMaxHz * N / kFs);
    std::vector<std::pair<double, double>> c;   // power, hz
    for (int k = std::max(1, k0); k <= k1; k++) {
        if (s.psd[k] >= s.psd[k - 1] && s.psd[k] > s.psd[k + 1]) {
            const double a = std::log(s.psd[k - 1] + 1e-30), b = std::log(s.psd[k] + 1e-30), d = std::log(s.psd[k + 1] + 1e-30);
            const double den = a - 2 * b + d;
            const double off = den < 0 ? 0.5 * (a - d) / den : 0;
            c.push_back({s.psd[k], (k + off) * kFs / N});
        }
    }
    std::sort(c.begin(), c.end(), [](auto& a, auto& b) { return a.first > b.first; });
    for (auto& e : c) {
        bool near = false;
        for (auto& o : out) if (std::abs(o.hz - e.second) < 40) near = true;
        if (near) continue;
        out.push_back({e.second, 10 * std::log10(e.first / med)});
        if ((int)out.size() >= most) break;
    }
    return out;
}

}  // namespace dect2::kacw
