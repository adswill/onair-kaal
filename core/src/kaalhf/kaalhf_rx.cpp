// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// KAAL-HF receiver: streaming decimation, burst start, speed, clock tracking, demodulation of all four speeds, LDPC, frames.
#include "dect2/common/per_thread.h"
#include "dect2/kaalhf/kaalhf.h"
#include "dect2/kaalm/ldpc_long.h"
#include "dect2/kaalm/ofdm.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <utility>

namespace dect2::kaalhf {

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr int kBlock = 480;            // internal samples per decimation block (multiple of 3)
constexpr int kWinLead = 6;            // FFT window starts this many samples before the end of the guard
constexpr int kVwGroup = 16;           // Very weak: crackles combined per timing measurement
constexpr int kVwSpecks = 192;         // specks per Very weak codeword
constexpr int kMaxFrames = 256;
constexpr size_t kJoinWindow = (size_t)(10 * kFs);      // how far back the crackle search looks
constexpr size_t kJoinStep = (size_t)(1.6 * kFs);       // and how often

const kaalm::LdpcLong& code(Speed s) {
    static const kaalm::LdpcLong c[4] = {
        kaalm::LdpcLong(params(Speed::VeryWeak).ldpcKb, params(Speed::VeryWeak).ldpcZ, 1),
        kaalm::LdpcLong(params(Speed::Weak).ldpcKb, params(Speed::Weak).ldpcZ, 1),
        kaalm::LdpcLong(params(Speed::Normal).ldpcKb, params(Speed::Normal).ldpcZ, 1),
        kaalm::LdpcLong(params(Speed::Fast).ldpcKb, params(Speed::Fast).ldpcZ, 1)};
    return c[(int)s];
}

// DFT kernel for the 48-sample window: exp(-j 2 pi f_k (m - kWinLead) / fs), so a clean cell comes out as X_k.
const std::array<std::array<cf, kUseful>, kCarriers>& dftTable() {
    static const auto t = [] {
        std::array<std::array<cf, kUseful>, kCarriers> t{};
        for (int k = 0; k < kCarriers; k++)
            for (int m = 0; m < kUseful; m++) {
                const double ph = -2 * kPi * (carrierHz(k) - kCentreHz) * (m - kWinLead) / kFs;
                t[k][m] = cf((float)std::cos(ph), (float)std::sin(ph));
            }
        return t;
    }();
    return t;
}

// Very weak templates over a 240-sample speck: the slide (dir 0 = up, 1 = down) and the 24 carrier tones, phase as sent.
struct VwTables {
    std::array<std::vector<cf>, 2> slide;
    std::array<std::vector<cf>, kCarriers> tone;
    VwTables() {
        const int L = 4 * kSlot;
        for (int dir = 0; dir < 2; dir++) {
            slide[dir].resize(L);
            double ph = 0;
            for (int m = 0; m < L; m++) {
                ph += 2 * kPi * (dir ? -1.0 : 1.0) * (-90.0 + 180.0 * (m + 0.5) / L) / kFs;
                slide[dir][m] = cf((float)std::cos(ph), (float)std::sin(ph));
            }
        }
        for (int k = 0; k < kCarriers; k++) {
            tone[k].resize(L);
            for (int m = 0; m < L; m++) {
                const double ph = 2 * kPi * (carrierHz(k) - kCentreHz) * (m + 1) / kFs;
                tone[k][m] = cf((float)std::cos(ph), (float)std::sin(ph));
            }
        }
    }
};
const VwTables& vwTables() { static const VwTables t; return t; }

// Internal-rate response of interpolateToAir then decimateFromAir (symmetric, taps -kFh .. kFh), and its value at each carrier.
constexpr int kFh = 14;
struct BandResp {
    std::array<double, 2 * kFh + 1> f{};
    std::array<double, kCarriers> F{};
    BandResp() {
        std::vector<cf> imp(64, cf(0, 0));
        imp[32] = cf(1, 0);
        const auto air = interpolateToAir(imp);
        const auto y = decimateFromAir(air.data(), air.size());
        for (int j = -kFh; j <= kFh; j++) f[j + kFh] = y[32 + j].real();
        for (int k = 0; k < kCarriers; k++) {
            double v = 0;
            for (int j = -kFh; j <= kFh; j++) v += f[j + kFh] * std::cos(2 * kPi * (carrierHz(k) - kCentreHz) * j / kFs);
            F[k] = v;
        }
    }
};
const BandResp& bandResp() { static const BandResp b; return b; }

double logI0(double x) {
    if (x < 3.75) { const double t = x * x / 4; return std::log1p(t + t * t / 4 + t * t * t / 36 + t * t * t * t / 576); }
    return x - 0.5 * std::log(2 * kPi * x) + std::log1p(1.0 / (8 * x) + 9.0 / (128 * x * x));
}
double lse(double a, double b) { return a > b ? a + std::log1p(std::exp(b - a)) : b + std::log1p(std::exp(a - b)); }
}  // namespace

struct KaalHfReceiver::Impl {
    // decimation
    std::vector<cf> air;          // pending air samples; air[0] is 120 samples before the next block's first output
    std::vector<cf> x;            // internal-rate samples kept
    KaalHfSync sync;
    std::vector<RxFrame> out;
    double base = 0;              // x[0] counted from the start of the input
    int bursts = 0;
    bool flushing = false;

    enum class St { Search, Speed, Data } st = St::Search;
    size_t searchFrom = 0;
    size_t joinFrom = 0;          // the crackle search uses nothing before this (end of the last burst)
    KaalHfSync::CrackleCache crackleCache;
    size_t joinDone = 0;          // x.size() at the last crackle search
    bool joined = false;          // this burst was found from its crackles, its offset is not known yet
    double cOff = 0;              // FFT window shift to the middle of the paths (samples)
    // the last burst, to go on with it after a long fade
    struct { bool any = false, finished = false, freqOk = false; double start = 0; Speed s = Speed::Weak; int cw = 0; double freq = 0; } prev;
    VDetect v;
    Speed s = Speed::Weak;
    double freqHz = 0;            // carrier offset removed from the data
    // clock
    std::unique_ptr<CrackleTracker> tracker;
    std::vector<int> sched;
    size_t vwNext = 0;            // next crackle (Very weak group tracker)
    double vwS0 = 0, vwS1 = 0, vwS2 = 0, vwSy = 0, vwSxy = 0, vwA = 0, vwB = 0;
    // layout
    std::vector<int> bodyOfData;  // data slot -> body slot
    int cw = 0, dStart = 0, dead = 0;
    double faint = 0;                  // last codeword: pilot power / noise (OFDM) or tone peak / noise (Very weak)
    std::map<int, bool> crackleSeen;   // body slot -> crackle found (measured so far, this burst)
    // coherent: residual offset from pilot pairs, grouped by the body-slot distance
    std::map<int, cf> pairSum;

    Impl() { air.assign(120, cf(0, 0)); }

    double slotStart(int slot) const {
        if (s != Speed::VeryWeak) return tracker->slotStart(slot);
        const double nominal = v.startSample + kVLen + (double)slot * kSlot;
        return nominal + vwA + vwB * (nominal - v.startSample);
    }
    int bodyOf(int d) {
        while ((int)bodyOfData.size() <= d) {
            const int need = 2 * (int)bodyOfData.size() + 4096;
            if ((int)sched.size() == 0 || sched.back() < need) sched = crackleSchedule(s, 2 * need);
            int b = bodyOfData.empty() ? -1 : bodyOfData.back();
            size_t ci = std::lower_bound(sched.begin(), sched.end(), b + 1) - sched.begin();
            for (b = b + 1;; b++) {
                while (ci < sched.size() && sched[ci] < b) ci++;
                if (ci < sched.size() && sched[ci] == b) continue;
                break;
            }
            bodyOfData.push_back(b);
        }
        return bodyOfData[d];
    }
    cf derot(long p) const {
        const double ph = -2 * kPi * freqHz * ((double)p - v.startSample) / kFs;
        return x[p] * cf((float)std::cos(ph), (float)std::sin(ph));
    }

    void decimate(bool all) {
        const size_t need = (size_t)kDecim * (kBlock + 24) + 1;
        if (all) air.resize(air.size() + need, cf(0, 0));
        while (air.size() >= need) {
            const auto y = decimateFromAir(air.data(), need);
            x.insert(x.end(), y.begin() + 12, y.begin() + 12 + kBlock);
            air.erase(air.begin(), air.begin() + (long)kDecim * kBlock);
        }
    }

    void trimTo(size_t keepFrom) {
        if (keepFrom == 0) return;
        x.erase(x.begin(), x.begin() + (long)keepFrom);
        base += (double)keepFrom;
        searchFrom -= std::min(searchFrom, keepFrom);
        joinFrom -= std::min(joinFrom, keepFrom);
        joinDone -= std::min(joinDone, keepFrom);
    }

    void startBurst(const VDetect& d) {
        const size_t keep = (size_t)std::max(0.0, d.startSample - 64);
        trimTo(keep);
        v = d;
        v.startSample -= (double)keep;
        st = St::Speed;
    }

    void startData(Speed sp, double f) {
        s = sp;
        freqHz = f;
        sched.clear();
        bodyOfData.clear();
        tracker.reset();
        if (s != Speed::VeryWeak) tracker = std::make_unique<CrackleTracker>(s, v);
        vwNext = 0; vwS0 = vwS1 = vwS2 = vwSy = vwSxy = vwA = vwB = 0;
        cw = 0; dStart = 0; dead = 0;
        cOff = 0;
        freqKnown = false;
        freqOk = false;
        crackleSeen.clear();
        pairSum.clear();
        st = St::Data;
    }
    bool freqKnown = false;
    bool freqOk = false;          // a codeword of this burst decoded with the offset in use

    // Data slots of the codeword that starts at d0: its end, and for the OFDM speeds the (d, k) of its cells in code order.
    int codewordSlots(int d0, std::vector<std::pair<int, int>>* cells) const {
        if (s == Speed::VeryWeak) return d0 + 4 * kVwSpecks;
        const int nc = code(s).n() / params(s).bitsPerCell;
        int d = d0;
        for (int got = 0; got < nc; d++)
            for (int k = 0; k < kCarriers && got < nc; k++)
                if (!isPilot(s, k, d) && cellOn(s, k, d)) {
                    got++;
                    if (cells) cells->emplace_back(d, k);
                }
        return d;
    }

    // No V seen: look for a burst by its crackles and go on from the first codeword that is still whole in the buffer.
    bool tryJoin() {
        if (x.size() < joinDone + kJoinStep && !flushing) return false;
        if (flushing && x.size() == joinDone) return false;
        joinDone = x.size();
        const size_t from = std::max(joinFrom, x.size() > kJoinWindow ? x.size() - kJoinWindow : 0);
        const auto j = sync.findCrackles(x, from, x.size(), &crackleCache, base);
        if (!j) return false;
        const double dist = std::max(0.0, (double)x.size() - j->startSample);
        const bool same = prev.any && prev.s == j->speed && std::fabs(base + j->startSample - prev.start) < 30 + 2.5e-4 * dist;
        if (same && prev.finished) return false;
        v = VDetect{};
        v.startSample = j->startSample;
        const bool freqFromPrev = same && prev.freqOk;   // an offset no codeword decoded with may have been measured on noise
        startData(j->speed, freqFromPrev ? prev.freq : 0.0);
        joined = !freqFromPrev;
        if (freqFromPrev) v.offsetHz = prev.freq;
        if (!same) bursts++;
        while (cw < kMaxFrames && ((same && cw < prev.cw) || slotStart(bodyOf(dStart)) < (double)joinFrom + 1)) {
            dStart = codewordSlots(dStart, nullptr);
            cw++;
        }
        if (s == Speed::VeryWeak) {
            sched = crackleSchedule(s, 2 * bodyOf(dStart) + 8192);
            while (slotStart(sched[vwNext]) < (double)from + 1) vwNext++;
        }
        static const bool dbg = std::getenv("KAALHF_DEBUG") != nullptr;
        if (dbg) std::fprintf(stderr, "  join %s start %.1f score %.1f cw %d same %d\n", params(s).name, base + v.startSample, j->score, cw, same);
        return true;
    }

    // Carrier offset from the first codeword. The sweeps alone can be 20 .. 40 Hz off in fading (the two sweeps may peak on different
    // paths: 1 ms apart = 21 Hz), and a joined burst has no V at all. OFDM: pilot pairs; Very weak: energy on the tones.
    void acquireFreq(int dEnd) {
        freqKnown = true;
        const double f0 = joined ? 0.0 : v.offsetHz, range = joined ? 112.0 : 56.0;
        if (s == Speed::VeryWeak) {
            const double own = joined ? 0.0 : vwEnergy(f0);
            std::vector<double> m;
            constexpr double step = 4;
            const int H = (int)(range / step);
            for (int i = -H; i <= H; i++) m.push_back(vwEnergy(f0 + i * step));
            const int b = (int)(std::max_element(m.begin(), m.end()) - m.begin());
            double f = f0 + (b - H) * step;
            if (b > 0 && b < 2 * H) {
                const double den = m[b - 1] - 2 * m[b] + m[b + 1];
                if (den < 0) f += step * std::clamp(0.5 * (m[b - 1] - m[b + 1]) / den, -0.5, 0.5);
            }
            if (joined || (std::fabs(f - f0) > 5 && m[b] > 1.04 * own)) freqHz = f;
            return;
        }
        const auto& F = dftTable();
        const int d1 = std::min(dEnd, dStart + 160);
        double best = -1, bestF = f0;
        constexpr double step = 8;
        const double keepF = freqHz;
        for (double fc = f0 - range; fc <= f0 + range + 0.1; fc += step) {
            freqHz = fc;
            std::vector<std::array<cf, kCarriers>> Y((size_t)(d1 - dStart));
            for (int d = dStart; d < d1; d++) {
                const int b = bodyOf(d);
                const long n0 = std::lround(slotStart(b)) + kCp - kWinLead;
                std::array<cf, kUseful> sm;
                for (int m = 0; m < kUseful; m++) {
                    const long p = n0 + m;
                    sm[m] = p >= 0 && p < (long)x.size() ? derot(p) / buzzGain(s, (double)(kVLen + b * kSlot + kCp - kWinLead + m) / kFs) : cf(0, 0);
                }
                for (int k = 0; k < kCarriers; k += 2) {
                    if (!isPilot(s, k, d)) continue;
                    cf acc(0, 0);
                    for (int m = 0; m < kUseful; m++) acc += sm[m] * F[k][m];
                    Y[d - dStart][k] = acc * pilotSign(s, k, d);
                }
            }
            std::map<int, cf> z;
            for (int d = dStart; d + 4 < d1; d++)
                for (int k = 0; k < kCarriers; k += 2)
                    if (isPilot(s, k, d)) z[bodyOf(d + 4) - bodyOf(d)] += Y[d + 4 - dStart][k] * std::conj(Y[d - dStart][k]);
            for (double r = -step / 2; r <= step / 2; r += 0.5) {
                cf a(0, 0);
                for (const auto& [db, c] : z) a += c * std::polar(1.f, (float)(-2 * kPi * r * db * kSlot / kFs));
                if (a.real() > best) { best = a.real(); bestF = fc + r; }
            }
        }
        freqHz = std::fabs(bestF - keepF) > 2 || joined ? bestF : keepF;
    }

    // Very weak: mean energy of the strongest tone per group over the first 64 specks at carrier offset f.
    double vwEnergy(double f) {
        const auto& T = vwTables();
        const int L = 4 * kSlot;
        const double keep = freqHz;
        freqHz = f;
        std::vector<cf> u(L), w(L);
        double sum = 0;
        for (int sp = 0; sp < kVwSpecks; sp += 3) {
            for (int q = 0; q < 4; q++) {
                const int b = bodyOf(dStart + 4 * sp + q);
                const long s0 = std::lround(slotStart(b));
                for (int m = 0; m < kSlot; m++) {
                    const long p = s0 + m;
                    u[q * kSlot + m] = p >= 0 && p < (long)x.size() ? derot(p) * buzzGain(s, (double)(kVLen + b * kSlot + m) / kFs) : cf(0, 0);
                }
            }
            float mx[3] = {0, 0, 0};
            for (int dir = 0; dir < 2; dir++) {
                for (int m = 0; m < L; m++) w[m] = u[m] * std::conj(T.slide[dir][m]);
                for (int k = 0; k < kCarriers; k++) {
                    cf acc(0, 0);
                    const cf* t = T.tone[k].data();
                    for (int m = 0; m < L; m++) acc += w[m] * std::conj(t[m]);
                    mx[k % 3] = std::max(mx[k % 3], std::norm(acc));
                }
            }
            sum += mx[0] + mx[1] + mx[2];
        }
        freqHz = keep;
        return sum;
    }

    void endBurst(double atSample, bool finished = false) {
        st = St::Search;
        prev = {true, finished, freqOk, base + v.startSample, s, cw, freqHz};
        tracker.reset();
        searchFrom = (size_t)std::max(0.0, std::min(atSample, (double)x.size()));
        joinFrom = searchFrom;
        joinDone = searchFrom;
        dead = 0;
    }

    void run() {
        for (;;) {
            if (st == St::Search) {
                const int margin = kVLen + 64;
                if (x.size() < searchFrom + (size_t)margin + 240) {
                    if (!flushing) return;
                    if (x.size() < (size_t)margin) return;
                }
                auto d = sync.findStart(x, searchFrom);
                if (!d) {
                    const size_t tested = x.size() > (size_t)margin ? x.size() - margin : 0;
                    searchFrom = std::max(searchFrom, tested);
                    if (!tryJoin()) {
                        const size_t old = x.size() > kJoinWindow ? x.size() - kJoinWindow : 0;
                        trimTo(std::min(searchFrom > 64 ? searchFrom - 64 : 0, std::max(old, joinFrom)));
                        return;
                    }
                } else {
                    startBurst(*d);
                }
            }
            if (st == St::Speed) {
                const long body = (long)std::lround(v.startSample) + kVLen;
                const long avail = (long)x.size() - body;
                const long need1 = (long)(1.6 * kFs) + kSlot, need4 = (long)(6.4 * kFs) + kSlot;
                if (avail < need1 && !flushing) return;
                float sc[4];
                Speed sp = sync.identifySpeed(x, v, sc, 1.6);
                float best = sc[(int)sp], second = -2.f;
                for (int i = 0; i < 4; i++) if (i != (int)sp) second = std::max(second, sc[i]);
                if (best - second < 0.03f && avail < need4 && !flushing) return;   // wait for the longer look
                // the crackles know better when they stand out
                int shift[4], cb = 0;
                float cs[4];
                for (int i = 0; i < 4; i++) {
                    cs[i] = sync.crackleScore(x, v, (Speed)i, avail >= need4 ? 6.4 : 1.6, shift[i]);
                    if (cs[i] > cs[cb]) cb = i;
                }
                float c2 = -1e9f;
                for (int i = 0; i < 4; i++) if (i != cb) c2 = std::max(c2, cs[i]);
                if (cs[cb] > 8.f && cs[cb] > c2 + 3.f) {
                    sp = (Speed)cb;
                    if (std::abs(shift[cb]) > 3) v.startSample += shift[cb];
                }
                startData(sp, v.offsetHz);
                joined = false;
                bursts++;
            }
            if (st == St::Data) {
                if (!dataStep()) return;
            }
        }
    }

    // Very weak clock: crackles combined in groups of kVwGroup, peak of the summed matched-filter profile.
    void vwTrack() {
        static const std::vector<cf> chirp = crackleChirp();
        constexpr int W = 8;
        if (sched.empty()) sched = crackleSchedule(s, 8192);
        for (;;) {
            if (vwNext + kVwGroup > sched.size()) sched = crackleSchedule(s, 2 * sched.back() + 64);
            const int lastSlot = sched[vwNext + kVwGroup - 1];
            if (slotStart(lastSlot) + kSlot + W + 2 >= (double)x.size()) return;
            std::array<double, 2 * W + 1> prof{};
            for (int g = 0; g < kVwGroup; g++) {
                const int slot = sched[vwNext + g];
                const double st = slotStart(slot);
                const long s0 = (long)std::lround(st);
                double e = 0;
                int ne = 0;
                for (int i = 4; i < kCrackleLead - 4 - W / 2; i++) if (s0 + i >= 0) { e += std::norm(x[s0 + i]); ne++; }
                const double nv = std::max(1e-12, ne ? e / ne : 1.0);
                for (int i = -W; i <= W; i++) {
                    const long p = s0 + kCrackleLead + i;
                    if (p < 0) continue;
                    cf acc(0, 0);
                    for (int n = 0; n < kCrackleLen; n++) acc += x[p + n] * std::conj(chirp[n]);
                    prof[i + W] += std::norm(acc) / (kCrackleLen * nv);
                }
            }
            int bi = 0;
            for (int i = 1; i <= 2 * W; i++) if (prof[i] > prof[bi]) bi = i;
            const double peak = prof[bi];
            const bool found = peak > kVwGroup + 5.0 * std::sqrt((double)kVwGroup);
            if (found) {
                double off = bi - W;
                if (bi > 0 && bi < 2 * W) {
                    const double ym = std::sqrt(prof[bi - 1]), y0 = std::sqrt(prof[bi]), yp = std::sqrt(prof[bi + 1]);
                    const double den = ym - 2 * y0 + yp;
                    if (den < 0) off += std::clamp(0.5 * (ym - yp) / den, -0.5, 0.5);
                }
                // error at the group's centre: prediction (rounded) + peak offset - nominal
                double xc = 0, yc = 0;
                for (int g = 0; g < kVwGroup; g++) {
                    const int slot = sched[vwNext + g];
                    const double nominal = v.startSample + kVLen + (double)slot * kSlot;
                    xc += nominal - v.startSample;
                    yc += std::lround(slotStart(slot)) + off - nominal;
                }
                xc /= kVwGroup; yc /= kVwGroup;
                const double w = peak / kVwGroup - 1.0;
                vwS0 += w; vwS1 += w * xc; vwS2 += w * xc * xc; vwSy += w * yc; vwSxy += w * xc * yc;
                const double det = vwS0 * vwS2 - vwS1 * vwS1;
                if (det > 1e-6 * vwS0 * vwS2 && det > 0) {
                    vwB = std::clamp((vwS0 * vwSxy - vwS1 * vwSy) / det, -2e-4, 2e-4);
                    vwA = (vwSy - vwB * vwS1) / vwS0;
                } else {
                    vwA = vwSy / vwS0;
                }
            }
            for (int g = 0; g < kVwGroup; g++) crackleSeen[sched[vwNext + g]] = found;
            vwNext += kVwGroup;
        }
    }

    // Decodes the next codeword if its samples are in. Returns false when it must wait for more input (or the burst ended
    // and nothing more is to be done right now).
    bool dataStep() {
        if (s == Speed::VeryWeak) vwTrack();
        else for (const auto& r : tracker->run(x)) crackleSeen[r.slot] = r.found;
        const auto& c = code(s);
        const int n = c.n();
        std::vector<float> stream(n, 0.f);
        int dEnd = 0;
        bool present = true;
        std::vector<Known> kn;
        std::vector<std::pair<int, int>> cellsOf;
        float snr = 0;
        if (s == Speed::VeryWeak) {
            dEnd = dStart + 4 * kVwSpecks;
            const double endPos = slotStart(bodyOf(dEnd - 1)) + kSlot;
            const double readyPos = endPos + (flushing ? 0 : (kVwGroup * 14) * kSlot);   // the next crackle group too
            if (endPos + 2 > (double)x.size()) { if (flushing) endBurst(x.size()); return flushing ? true : false; }
            if (readyPos > (double)x.size() && !flushing) return false;
            if (flushing) vwTrack();
            if (!freqKnown) acquireFreq(dEnd);
            present = demodVw(stream, snr);
        } else {
            std::vector<std::pair<int, int>> cells;   // (d, k) in code-cell order
            dEnd = codewordSlots(dStart, &cells);
            const double endPos = slotStart(bodyOf(dEnd - 1)) + kSlot;
            const double readyPos = slotStart(bodyOf(dEnd + 8)) + 24 * kSlot;
            if (endPos + 2 > (double)x.size()) { if (flushing) endBurst(x.size()); return flushing ? true : false; }
            if (readyPos > (double)x.size() && !flushing) return false;
            if (!freqKnown) acquireFreq(dEnd);
            present = demodOfdm(cells, stream, snr, kn);
            cellsOf = std::move(cells);
        }
        // de-interleave, decode, frame
        const auto& perm = interleaver(s);
        std::vector<float> llr(n);
        for (int j = 0; j < n; j++) llr[j] = stream[perm[j]];
        std::vector<uint8_t> hard(n);
        std::vector<float> post(n);
        const int K = frameInfoBytes(s);
        std::vector<uint8_t> info(K);
        auto tryDecode = [&] {
            c.decode(llr.data(), post.data(), hard.data(), s == Speed::VeryWeak ? 20 : 50);   // Very weak: short inner runs, see below
            std::fill(info.begin(), info.end(), 0);
            for (int i = 0; i < c.k(); i++) info[i / 8] |= (uint8_t)(((hard[i] ^ whiten(i)) & 1) << (7 - i % 8));
            return crc16(info.data(), K - 2) == (uint16_t)(info[K - 2] << 8 | info[K - 1]);
        };
        bool ok = tryDecode();
        // Very weak: iterative demapping, 10 outer x 20 decoder iterations. The decoder's extrinsic LLRs go back into the MFSK
        // symbol metrics as a priori (about 1 dB in AWGN against one 50-iteration pass).
        constexpr int vwOuter = 10;
        if (s == Speed::VeryWeak && present) {
            std::vector<float> ext(n);
            for (int it = 0; it < vwOuter && !ok; it++) {
                for (int j = 0; j < n; j++) ext[perm[j]] = std::clamp(post[j] - llr[j], -30.f, 30.f);
                vwLlr(ext.data(), stream);
                for (int j = 0; j < n; j++) llr[j] = stream[perm[j]];
                ok = tryDecode();
            }
        }
        static const bool forceRefine = std::getenv("KAALHF_DEBUG2") != nullptr;   // measurement: always run both passes
        for (int pass = 0; pass < 2 && (!ok || forceRefine) && s != Speed::VeryWeak && present; pass++) {
            std::vector<float> ps(n);
            for (int j = 0; j < n; j++) ps[perm[j]] = post[j];
            refineOfdm(cellsOf, ps, kn, stream);
            for (int j = 0; j < n; j++) llr[j] = stream[perm[j]];
            ok = tryDecode();
            if (std::getenv("KAALHF_DEBUG2")) std::fprintf(stderr, "    pass %d: snr %.1f -> %.1f ok %d\n", pass, snr, 10 * std::log10(ow.P / ow.N0), ok);
        }
        const double endPos = slotStart(bodyOf(dEnd - 1)) + kSlot;
        // The burst goes on while the signal is there: the cells' power or the crackles of this codeword's span. It ends at the
        // good last frame, or after two codewords in a row with neither. Every codeword tried while it goes on comes out.
        int seen = 0, found = 0;
        for (auto it = crackleSeen.lower_bound(bodyOf(dStart)); it != crackleSeen.end() && it->first <= bodyOf(dEnd - 1); ++it) {
            seen++;
            found += it->second;
        }
        crackleSeen.erase(crackleSeen.begin(), crackleSeen.lower_bound(bodyOf(dEnd - 1) + 1));
        const bool alive = ok || present || faint > (s == Speed::VeryWeak ? 3.6 : 1.25) || (found >= 2 && 4 * found >= seen);
        dead = alive ? 0 : dead + 1;
        static const bool dbg = std::getenv("KAALHF_DEBUG") != nullptr;
        if (dbg) std::fprintf(stderr, "    cw %d ok %d present %d faint %.2f crackles %d/%d dead %d\n", cw, ok, present, faint, found, seen, dead);
        RxFrame f;
        f.speed = s;
        f.burst = bursts;
        f.crcOk = ok;
        f.snrDb = snr;
        f.index = -1;
        f.burstStart = base + v.startSample;
        f.offsetHz = freqHz + (s == Speed::VeryWeak ? 0.0 : ow.fres);
        if (ok) {
            f.index = info[0];
            f.last = (info[1] & 0x80) != 0;
            f.payload.assign(info.begin() + 2, info.end() - 2);
            if (f.last) {
                while (!f.payload.empty() && f.payload.back() == 0) f.payload.pop_back();
                if (!f.payload.empty() && f.payload.back() == 0x80) f.payload.pop_back();
            }
        }
        const bool lastOk = ok && f.last;
        if (ok) freqOk = true;
        else if (joined && !freqOk) freqKnown = false;   // joined where nothing was received: measure the offset again on the next codeword
        if (alive) out.push_back(std::move(f));
        cw++;
        dStart = dEnd;
        if (lastOk || dead >= 2 || cw >= kMaxFrames) {
            endBurst(endPos, lastOk);
        }
        return true;
    }

    bool demodVw(std::vector<float>& stream, float& snrOut) {
        const auto& T = vwTables();
        const int L = 4 * kSlot;
        const int speck0 = dStart / 4;
        std::vector<std::array<float, 2 * kCarriers>> E(kVwSpecks);
        std::vector<cf> u(L), w(L);
        for (int sp = 0; sp < kVwSpecks; sp++) {
            double gg = 0;
            for (int q = 0; q < 4; q++) {
                const int b = bodyOf(4 * (speck0 + sp) + q);
                const long s0 = std::lround(slotStart(b));
                for (int m = 0; m < kSlot; m++) {
                    const float g = buzzGain(s, (double)(kVLen + b * kSlot + m) / kFs);
                    const long p = s0 + m;
                    u[q * kSlot + m] = (p >= 0 && p < (long)x.size()) ? derot(p) * g : cf(0, 0);
                    gg += g * g;
                }
            }
            const float nrm = (float)(1.0 / std::sqrt(gg));
            for (int dir = 0; dir < 2; dir++) {
                for (int m = 0; m < L; m++) w[m] = u[m] * std::conj(T.slide[dir][m]);
                for (int k = 0; k < kCarriers; k++) {
                    cf acc(0, 0);
                    const cf* t = T.tone[k].data();
                    for (int m = 0; m < L; m++) acc += w[m] * std::conj(t[m]);
                    E[sp][dir * kCarriers + k] = std::norm(acc * nrm);
                }
            }
        }
        // noise from the median of all hypotheses, signal from the strongest per group nearby
        std::vector<float> all;
        all.reserve((size_t)kVwSpecks * 2 * kCarriers);
        for (const auto& e : E) all.insert(all.end(), e.begin(), e.end());
        std::nth_element(all.begin(), all.begin() + all.size() / 2, all.end());
        const double sig2 = std::max(1e-20, all[all.size() / 2] / 0.693);
        std::vector<double> mx((size_t)kVwSpecks * 3);
        for (int sp = 0; sp < kVwSpecks; sp++)
            for (int g = 0; g < 3; g++) {
                float m = 0;
                for (int dir = 0; dir < 2; dir++) for (int i = 0; i < 8; i++) m = std::max(m, E[sp][dir * kCarriers + 3 * i + g]);
                mx[sp * 3 + g] = m;
            }
        double mean = 0;
        for (double m : mx) mean += m;
        mean /= mx.size();
        snrOut = (float)(10 * std::log10(std::max(1e-3, mean / sig2 - 1.0)));
        // Amplitude from the strongest hypothesis per group (tried: the unbiased sum of all 16 minus the noise; worse here).
        const int H = 6;
        vwMet.assign((size_t)kVwSpecks * 3, {});
        for (int sp = 0; sp < kVwSpecks; sp++) {
            double acc = 0;
            int cnt = 0;
            for (int j = std::max(0, sp - H); j <= std::min(kVwSpecks - 1, sp + H); j++)
                for (int g = 0; g < 3; g++) { acc += mx[j * 3 + g]; cnt++; }
            const double a2 = std::max(acc / cnt - sig2, 0.25 * sig2);
            const double kA = 2 * std::sqrt(a2) / sig2;
            for (int g = 0; g < 3; g++)
                for (int dir = 0; dir < 2; dir++)
                    for (int i = 0; i < 8; i++) {
                        const int val = (i - specRot(s, speck0 + sp, g)) & 7;
                        vwMet[sp * 3 + g][val * 2 + dir] = (float)logI0(kA * std::sqrt((double)E[sp][dir * kCarriers + 3 * i + g]));
                    }
        }
        vwLlr(nullptr, stream);
        faint = mean / sig2;
        return mean / sig2 > 4.0;
    }

    // Very weak symbol metrics: per speck and group, log-likelihood of each of the 16 symbols (val * 2 + slide bit).
    std::vector<std::array<float, 16>> vwMet;

    // Bit LLRs (stream order) from vwMet, with a priori LLRs `pri` (stream order, log P0/P1; null = none) on the other three bits
    // of the symbol: the extrinsic part only, so the decoder can take it as fresh channel input.
    void vwLlr(const float* pri, std::vector<float>& stream) const {
        for (size_t q = 0; q < vwMet.size(); q++) {
            const float* pa = pri ? pri + 4 * q : nullptr;
            double l0[4], l1[4];
            for (int b = 0; b < 4; b++) l0[b] = l1[b] = -1e300;
            for (int v = 0; v < 16; v++) {
                const int bits[4] = {(v >> 3) & 1, (v >> 2) & 1, (v >> 1) & 1, v & 1};
                double ap[4] = {0, 0, 0, 0}, apAll = 0;
                if (pa)
                    for (int b = 0; b < 4; b++) { ap[b] = bits[b] ? -0.5 * pa[b] : 0.5 * pa[b]; apAll += ap[b]; }
                for (int b = 0; b < 4; b++) {
                    const double met = vwMet[q][v] + apAll - ap[b];
                    double& t = bits[b] ? l1[b] : l0[b];
                    t = t < -1e299 ? met : lse(t, met);
                }
            }
            for (int b = 0; b < 4; b++) stream[4 * q + b] = (float)std::clamp(l0[b] - l1[b], -50.0, 50.0);
        }
    }

    // Weak / Normal / Fast front: FFT of every data slot around the codeword, the residual offset from pilot pairs, the noise
    // from the off cells. Then the channel by 2-D Wiener smoothing (see estimate()).
    struct OfdmWin {
        int D0 = 0, N = 0;
        std::vector<std::array<cf, kCarriers>> Y, rawY;   // rawY: as received (Y may have the leak taken off)
        std::vector<double> wN, tSlot;
        double fres = 0, N0 = 1e-20, slope = 0, P = 1;
    };
    OfdmWin ow;

    // Known cells (pilots, later also decided data cells): raw channel h = Y / X with the residual offset and the delay slope
    // taken out, and its noise variance.
    struct Known { int i, k; cf h; float nv; };

    // h at (i, k) from the known cells: Wiener weights from r(dt, dk) = exp(-2 pi^2 sd^2 dt^2) * sinc(100 Hz dk W), sized for
    // <= 1 Hz Doppler spread (sd = 0.6 Hz) and <= 2 ms delay spread (W = 3 ms around the codeword's mean delay). err: MMSE.
    void estimate(const std::vector<Known>& kn, const std::vector<std::vector<int>>& bySlot, int i, int k, cf& h, float& err) const {
        constexpr double sd = 0.6, W = 3e-3;
        constexpr int TW = 16, KW = 5, M = 28;
        auto rt = [&](double dt) { return std::exp(-2 * kPi * kPi * sd * sd * dt * dt); };
        auto rf = [&](int dk) {
            if (dk == 0) return 1.0;
            const double a = kPi * 100.0 * dk * W;
            return std::sin(a) / a;
        };
        std::vector<std::pair<double, int>>& cand = perThread<std::vector<std::pair<double, int>>, struct WienerCand>();
        cand.clear();
        for (int j = std::max(0, i - TW); j <= std::min(ow.N - 1, i + TW); j++) {
            const double r1 = rt(ow.tSlot[j] - ow.tSlot[i]);
            for (int q : bySlot[j]) {
                const int dk = kn[q].k - k;
                if (dk < -KW || dk > KW) continue;
                const double r = r1 * rf(dk);
                cand.emplace_back(std::fabs(r) * ow.P / (ow.P + kn[q].nv), q);
            }
        }
        const int m = std::min<int>(M, (int)cand.size());
        if (m == 0) { h = cf(0, 0); err = (float)ow.P; return; }
        std::partial_sort(cand.begin(), cand.begin() + m, cand.end(), [](auto& a, auto& b) { return a.first > b.first; });
        std::vector<double>&A = perThread<std::vector<double>, struct WienerA>(), &rv = perThread<std::vector<double>, struct WienerRv>(), &L = perThread<std::vector<double>, struct WienerL>();
        A.assign((size_t)m * m, 0); rv.assign(m, 0);
        for (int a = 0; a < m; a++) {
            const Known& ka = kn[cand[a].second];
            rv[a] = ow.P * rt(ow.tSlot[ka.i] - ow.tSlot[i]) * rf(ka.k - k);
            for (int b = 0; b <= a; b++) {
                const Known& kb = kn[cand[b].second];
                double v = ow.P * rt(ow.tSlot[ka.i] - ow.tSlot[kb.i]) * rf(ka.k - kb.k);
                if (a == b) v += ka.nv;
                A[(size_t)a * m + b] = v;
            }
        }
        // Cholesky (real symmetric), solve A w = r
        L = A;
        for (int a = 0; a < m; a++) {
            for (int b = 0; b <= a; b++) {
                double v = L[(size_t)a * m + b];
                for (int c = 0; c < b; c++) v -= L[(size_t)a * m + c] * L[(size_t)b * m + c];
                if (a == b) L[(size_t)a * m + a] = std::sqrt(std::max(v, 1e-30));
                else L[(size_t)a * m + b] = v / L[(size_t)b * m + b];
            }
        }
        std::vector<double>& z = perThread<std::vector<double>, struct WienerZ>();
        z.assign(m, 0);
        for (int a = 0; a < m; a++) {
            double v = rv[a];
            for (int c = 0; c < a; c++) v -= L[(size_t)a * m + c] * z[c];
            z[a] = v / L[(size_t)a * m + a];
        }
        for (int a = m - 1; a >= 0; a--) {
            double v = z[a];
            for (int c = a + 1; c < m; c++) v -= L[(size_t)c * m + a] * z[c];
            z[a] = v / L[(size_t)a * m + a];
        }
        std::complex<double> acc(0, 0);
        double wr = 0;
        for (int a = 0; a < m; a++) {
            const cf hv = kn[cand[a].second].h;
            acc += z[a] * std::complex<double>(hv.real(), hv.imag());
            wr += z[a] * rv[a];
        }
        h = cf((float)acc.real(), (float)acc.imag());
        err = (float)std::max(0.0, ow.P - wr);
    }

    cf undo(int i, int k) const {   // multiply a smoothed h by this to get the channel of cell (i, k)
        const double ph = 2 * kPi * ow.fres * ow.tSlot[i] + ow.slope * k;
        return cf((float)std::cos(ph), (float)std::sin(ph));
    }

    // Channel and LLRs for the codeword cells from the known cells.
    void equalise(const std::vector<Known>& kn, const std::vector<std::pair<int, int>>& cells, std::vector<float>& stream) const {
        std::vector<std::vector<int>> bySlot(ow.N);
        for (int q = 0; q < (int)kn.size(); q++) bySlot[kn[q].i].push_back(q);
        const int bps = params(s).bitsPerCell;
        for (size_t c = 0; c < cells.size(); c++) {
            const int i = cells[c].first - ow.D0, k = cells[c].second;
            cf h;
            float e;
            estimate(kn, bySlot, i, k, h, e);
            h *= undo(i, k);
            const float hh = std::max(1e-20f, std::norm(h));
            kaalm::qamDemap(ow.Y[i][k] / h, (float)(ow.N0 * ow.wN[i] + e) / hh, bps, &stream[c * bps]);
        }
    }

    // Noise from the off cells, the pilots (offset and mean delay taken out) as known cells, the channel power.
    // Noise only from slots [nLo, nHi) when given (after the leak is taken off the codeword's slots).
    void prepare(std::vector<Known>& kn, double& ep, int& np, int nLo = 0, int nHi = -1) {
        // noise from the off cells, pilot power for the presence check
        const auto& Y = ow.Y;
        const int D0 = ow.D0, N = ow.N;
        auto pil = [&](int i, int k) { return Y[i][k] / (float)(std::sqrt(2.0) * pilotSign(s, k, D0 + i)); };
        double en = 0;
        int nn = 0;
        ep = 0; np = 0;
        for (int i = 0; i < N; i++)
            for (int k = 0; k < kCarriers; k++) {
                if (isPilot(s, k, D0 + i)) { ep += std::norm(Y[i][k]) / wN(i); np++; }
                else if (!cellOn(s, k, D0 + i) && i >= nLo && (nHi < 0 || i < nHi)) { en += std::norm(Y[i][k]) / wN(i); nn++; }
            }
        ow.N0 = nn ? std::max(1e-20, en / nn) : 1e-20;
        // pilots, offset taken out; mean delay (phase slope across the band) from pilots two carriers apart, at most 2 slots apart
        kn.clear();
        for (int i = 0; i < N; i++)
            for (int k = 0; k < kCarriers; k += 2)
                if (isPilot(s, k, D0 + i))
                    kn.push_back({i, k, pil(i, k) * std::conj(undo(i, 0)), (float)(ow.N0 * ow.wN[i] / 2)});
        {
            std::vector<std::vector<int>> at(N);
            for (int q = 0; q < (int)kn.size(); q++) at[kn[q].i].push_back(q);
            cf zs(0, 0);
            for (int i = 0; i < N; i++)
                for (int q : at[i])
                    for (int j = std::max(0, i - 2); j <= std::min(N - 1, i + 2); j++)
                        for (int r : at[j])
                            if (kn[r].k == kn[q].k + 2) zs += kn[r].h * std::conj(kn[q].h);
            ow.slope = std::arg(zs) / 2;
        }
        double ph = 0, nvm = 0;
        for (auto& c : kn) {
            c.h *= std::polar(1.f, (float)(-ow.slope * c.k));
            ph += std::norm(c.h);
            nvm += c.nv;
        }
        ow.P = kn.empty() ? 1.0 : std::max(0.05 * ph / kn.size(), (ph - nvm) / kn.size());
    }

    bool demodOfdm(const std::vector<std::pair<int, int>>& cells, std::vector<float>& stream, float& snrOut,
                   std::vector<Known>& kn) {
        const auto& F = dftTable();
        const int dEnd = cells.back().first + 1;
        ow.D0 = std::max(0, dStart - 16);
        while (ow.D0 < dStart && slotStart(bodyOf(ow.D0)) < 16) ow.D0++;   // joined mid-burst
        int D1 = dEnd + 16;
        while (D1 > dEnd && slotStart(bodyOf(D1 - 1)) + kSlot + 1 > (double)x.size()) D1--;
        ow.N = D1 - ow.D0;
        const int D0 = ow.D0, N = ow.N;
        // The crackles follow one path; the window belongs in the middle of them (a 2 ms echo leaves 0.5 ms of guard). Measured as the
        // mean delay, then once more from the moved window.
        const auto pairsBefore = pairSum;
        double ep = 0;
        int np = 0;
        for (int pass = 0; pass < 3; pass++) {
        pairSum = pairsBefore;
        ow.Y.assign(N, {});
        ow.wN.assign(N, 0);
        ow.tSlot.assign(N, 0);
        for (int i = 0; i < N; i++) {
            const int b = bodyOf(D0 + i);
            const long n0 = std::lround(slotStart(b) + cOff) + kCp - kWinLead;
            std::array<cf, kUseful> sm;
            double w = 0;
            for (int m = 0; m < kUseful; m++) {
                const float g = buzzGain(s, (double)(kVLen + b * kSlot + kCp - kWinLead + m) / kFs);
                const long p = n0 + m;
                sm[m] = (p >= 0 && p < (long)x.size()) ? derot(p) / g : cf(0, 0);
                w += 1.0 / (g * g);
            }
            ow.wN[i] = w / kUseful;
            ow.tSlot[i] = (double)b * kSlot / kFs;
            for (int k = 0; k < kCarriers; k++) {
                cf acc(0, 0);
                for (int m = 0; m < kUseful; m++) acc += sm[m] * F[k][m];
                ow.Y[i][k] = acc / (float)kUseful;
            }
        }
        ow.rawY = ow.Y;
        const auto& Y = ow.Y;
        // residual offset from pilot pairs (first pilot inside this codeword)
        auto pil = [&](int i, int k) { return Y[i][k] / (float)(std::sqrt(2.0) * pilotSign(s, k, D0 + i)); };
        for (int i = dStart - D0; i < dEnd - D0; i++)
            for (int k = 0; k < kCarriers; k += 2)
                if (isPilot(s, k, D0 + i) && i + 4 < N) {
                    const int db = bodyOf(D0 + i + 4) - bodyOf(D0 + i);
                    pairSum[db] += pil(i + 4, k) * std::conj(pil(i, k));
                }
        double fw = 0, fs = 0;
        for (const auto& [db, z] : pairSum) {
            const double a = std::abs(z);
            fs += a * std::arg(z) / (2 * kPi * db * kSlot / kFs);
            fw += a;
        }
        ow.fres = fw > 0 ? fs / fw : 0.0;
        ow.slope = 0;
        prepare(kn, ep, np);
        const double tau = -ow.slope / (2 * kPi * 100.0 / kFs);
        if (pass == 2 || std::fabs(tau) < 1.0 || ep < 1.5 * ow.N0 * np) break;
        cOff = std::clamp(cOff + tau, -12.0, 12.0);
        }
        snrOut = (float)(10 * std::log10(std::max(1e-3, ow.P / ow.N0)));
        equalise(kn, cells, stream);
        faint = np ? ep / np / ow.N0 : 0.0;
        return np && ep / np > 1.5 * ow.N0;
    }
    double wN(int i) const { return ow.wN[i]; }

    // Mean symbol of a cell from its bit LLRs (positive = 0), Gray QAM as kaalm::qamMap.
    static cf softSymbol(const float* l, int bps) {
        const int m = bps / 2, M = 1 << m;
        float lev[8];
        uint8_t bb[6] = {0, 0, 0, 0, 0, 0};
        for (int i = 0; i < M; i++) {
            const unsigned g = (unsigned)i ^ ((unsigned)i >> 1);
            for (int b = 0; b < m; b++) bb[b] = (g >> (m - 1 - b)) & 1;
            lev[i] = kaalm::qamMap(bb, bps).real();
        }
        float out[2];
        for (int axis = 0; axis < 2; axis++) {
            double num = 0, den = 0;
            for (int i = 0; i < M; i++) {
                const unsigned g = (unsigned)i ^ ((unsigned)i >> 1);
                double lp = 0;
                for (int b = 0; b < m; b++) {
                    const double L = std::clamp((double)l[axis * m + b], -30.0, 30.0);
                    lp += ((g >> (m - 1 - b)) & 1) ? -std::log1p(std::exp(L)) : -std::log1p(std::exp(-L));
                }
                const double pr = std::exp(lp);
                num += pr * lev[i];
                den += pr;
            }
            out[axis] = (float)(num / std::max(den, 1e-30));
        }
        return cf(out[0], out[1]);
    }

    // Decision-aided pass. The buzz is divided out per sample, which is exact for one path only: an echo d samples late carries
    // g(n - d) / g(n), and where the sawtooth jumps that leaks between carriers. With the mean symbols from the first decode and
    // the channel as taps (least squares from the per-slot estimate), the leak is rebuilt and taken off; then the channel is
    // estimated again with the sure data cells as extra pilots.
    void refineOfdm(const std::vector<std::pair<int, int>>& cells, const std::vector<float>& postStream, std::vector<Known>& kn,
                    std::vector<float>& stream) {
        const int bps = params(s).bitsPerCell, D0 = ow.D0, N = ow.N;
        const auto& F = dftTable();
        // symbols per window slot (codeword slots only)
        const int i0 = cells.front().first - D0, i1 = cells.back().first - D0 + 1;
        std::vector<std::array<cf, kCarriers>> X(N);
        std::vector<std::array<signed char, kCarriers>> sure(N);
        for (int i = i0; i < i1; i++)
            for (int k = 0; k < kCarriers; k++) {
                X[i][k] = isPilot(s, k, D0 + i) ? cf((float)(std::sqrt(2.0) * pilotSign(s, k, D0 + i)), 0) : cf(0, 0);
                sure[i][k] = 0;
            }
        for (size_t c = 0; c < cells.size(); c++) {
            const int i = cells[c].first - D0, k = cells[c].second;
            X[i][k] = softSymbol(&postStream[c * bps], bps);
            bool ok = true;
            for (int j = 0; j < bps; j++) ok = ok && std::fabs(postStream[c * bps + j]) >= 8.f;
            sure[i][k] = ok;
        }
        // channel taps per slot and the leak
        {
            std::vector<std::vector<int>> bySlot(N);
            for (int q = 0; q < (int)kn.size(); q++) bySlot[kn[q].i].push_back(q);
            const double tauMean = -ow.slope / (2 * kPi * 100.0 / kFs);   // samples
            const int dc = (int)std::lround(tauMean);
            constexpr int T = 6, NT = 2 * T + 1;
            // regularised least squares H_k = sum_d c_d exp(-j 2 pi f_k d / fs): (A^H A + lam I)^-1 A^H, fixed per codeword
            std::vector<std::complex<double>> G((size_t)NT * kCarriers);
            {
                std::vector<std::complex<double>> A((size_t)kCarriers * NT), M((size_t)NT * NT);
                for (int k = 0; k < kCarriers; k++)
                    for (int t = 0; t < NT; t++)
                        A[(size_t)k * NT + t] = std::polar(1.0, -2 * kPi * (carrierHz(k) - kCentreHz) * (dc - T + t) / kFs);
                for (int a = 0; a < NT; a++)
                    for (int b = 0; b < NT; b++) {
                        std::complex<double> v = 0;
                        for (int k = 0; k < kCarriers; k++) v += std::conj(A[(size_t)k * NT + a]) * A[(size_t)k * NT + b];
                        M[(size_t)a * NT + b] = v + (a == b ? 0.05 * kCarriers : 0.0);
                    }
                // invert M (Gauss-Jordan) and form G = M^-1 A^H
                std::vector<std::complex<double>> I((size_t)NT * NT, 0);
                for (int a = 0; a < NT; a++) I[(size_t)a * NT + a] = 1;
                for (int a = 0; a < NT; a++) {
                    const auto piv = M[(size_t)a * NT + a];
                    for (int b = 0; b < NT; b++) { M[(size_t)a * NT + b] /= piv; I[(size_t)a * NT + b] /= piv; }
                    for (int r = 0; r < NT; r++) {
                        if (r == a) continue;
                        const auto f = M[(size_t)r * NT + a];
                        for (int b = 0; b < NT; b++) { M[(size_t)r * NT + b] -= f * M[(size_t)a * NT + b]; I[(size_t)r * NT + b] -= f * I[(size_t)a * NT + b]; }
                    }
                }
                for (int t = 0; t < NT; t++)
                    for (int k = 0; k < kCarriers; k++) {
                        std::complex<double> v = 0;
                        for (int u = 0; u < NT; u++) v += I[(size_t)t * NT + u] * std::conj(A[(size_t)k * NT + u]);
                        G[(size_t)t * kCarriers + k] = v;
                    }
            }
            for (int i = i0; i < i1; i++) {
                std::array<std::complex<double>, kCarriers> H;
                for (int k = 0; k < kCarriers; k++) {
                    cf h;
                    float e;
                    estimate(kn, bySlot, i, k, h, e);
                    h *= undo(i, k);
                    H[k] = std::complex<double>(h.real(), h.imag()) / bandResp().F[k];
                }
                std::array<std::complex<double>, NT> c;
                for (int t = 0; t < NT; t++) {
                    std::complex<double> v = 0;
                    for (int k = 0; k < kCarriers; k++) v += G[(size_t)t * kCarriers + k] * H[k];
                    c[t] = v;
                }
                // Leak = full model - clean model, both through the band response f (interpolate then decimate, applied after the
                // buzz at the sender): full(n) = sum_j ct_j g(n - j) s(n - j) / g(n), clean(n) = sum_j ct_j s(n - j), ct = c * f.
                const auto& br = bandResp();
                constexpr int NC = NT + 2 * kFh;
                std::array<std::complex<double>, NC> ct{};
                for (int t = 0; t < NT; t++)
                    for (int j = 0; j < 2 * kFh + 1; j++) ct[t + j] += c[t] * br.f[j];
                const int j0 = dc - T - kFh;   // delay of ct[0]
                const int b = bodyOf(D0 + i);
                auto sym = [&](int n) {   // cyclic symbol of this slot
                    std::complex<double> v = 0;
                    for (int k = 0; k < kCarriers; k++)
                        if (X[i][k] != cf(0, 0))
                            v += std::complex<double>(X[i][k].real(), X[i][k].imag()) *
                                 std::polar(1.0, 2 * kPi * (carrierHz(k) - kCentreHz) * (n - kCp) / kFs);
                    return v;
                };
                const int nLo = kCp - kWinLead - (j0 + NC - 1), nHi = kCp - kWinLead + kUseful - 1 - j0;
                std::array<std::complex<double>, kUseful + NC> sv;
                std::array<double, kUseful + NC> gv;
                for (int n = nLo; n <= nHi; n++) {
                    sv[n - nLo] = sym(n);
                    gv[n - nLo] = buzzGain(s, (double)(kVLen + b * kSlot + n) / kFs);
                }
                std::array<cf, kUseful> leak;
                for (int m = 0; m < kUseful; m++) {
                    const int n = kCp - kWinLead + m;
                    const double gn = gv[n - nLo];
                    std::complex<double> v = 0;
                    for (int t = 0; t < NC; t++) {
                        const int q = n - (j0 + t) - nLo;
                        v += ct[t] * (gv[q] / gn - 1.0) * sv[q];
                    }
                    leak[m] = cf((float)v.real(), (float)v.imag());
                }
                for (int k = 0; k < kCarriers; k++) {
                    cf acc(0, 0);
                    for (int m = 0; m < kUseful; m++) acc += leak[m] * F[k][m];
                    ow.Y[i][k] = ow.rawY[i][k] - acc / (float)kUseful;
                }
            }
        }
        // pilots again from the cleaned slots, then the sure data cells
        double ep;
        int np;
        prepare(kn, ep, np, i0, i1);
        for (size_t c = 0; c < cells.size(); c++) {
            const int i = cells[c].first - D0, k = cells[c].second;
            if (!sure[i][k]) continue;
            uint8_t bb[6];
            for (int j = 0; j < bps; j++) bb[j] = postStream[c * bps + j] < 0;
            const cf Xh = kaalm::qamMap(bb, bps);
            kn.push_back({i, k, ow.Y[i][k] / Xh * std::conj(undo(i, k)), (float)(ow.N0 * ow.wN[i] / std::norm(Xh))});
        }
        equalise(kn, cells, stream);
    }
};

KaalHfReceiver::KaalHfReceiver() : p_(std::make_unique<Impl>()) {}
KaalHfReceiver::~KaalHfReceiver() = default;

void KaalHfReceiver::push(const cf* air, size_t n) {
    for (size_t i = 0; i < n; i += 48000) {   // in steps, so a long block is searched like a live stream
        p_->air.insert(p_->air.end(), air + i, air + std::min(n, i + 48000));
        p_->decimate(false);
        p_->run();
    }
}

void KaalHfReceiver::flush() {
    p_->decimate(true);
    p_->flushing = true;
    p_->run();
    p_->flushing = false;
}

std::vector<RxFrame> KaalHfReceiver::take() { return std::exchange(p_->out, {}); }

bool KaalHfReceiver::assemble(const std::vector<RxFrame>& frames, std::vector<uint8_t>& out) {
    out.clear();
    int want = 0;
    for (const auto& f : frames) {
        if (!f.crcOk || f.index != want) return false;
        out.insert(out.end(), f.payload.begin(), f.payload.end());
        want++;
        if (f.last) return true;
    }
    return false;
}

}  // namespace dect2::kaalhf
