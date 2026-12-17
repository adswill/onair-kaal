// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#include "width_detect.h"
#include "dect2/dsp/fftutil.h"
#include "dect2/dsp/resampler.h"
#include <algorithm>
#include <cmath>
#include <deque>

namespace kaalapp {

using dect2::cf32;
using dect2::kaalm::ProfileId;

namespace {
constexpr double kBandEdgeDb = 6.0;
constexpr double kPi = 3.14159265358979323846;
constexpr int kClassRate[kClasses] = {48000, 96000, 192000, 384000, 768000, 1536000};
constexpr double kFillsSpan = 0.8;           // an occupied width this share of the input rate means the signal reaches past the edges
constexpr double kWindowSeconds = 0.5;       // one estimate per half second
constexpr float kCpThreshold = 0.08f;        // mean correlation at the symbol peak above the mean elsewhere
constexpr double kEdgeDb = 3.5;              // an occupied bin stands this far above the noise floor
constexpr double kMinPeakDb = 6.0;           // ... and the strongest part must stand this far above it, else there is no signal
constexpr double kMinWidthHz = 400;
constexpr double kOnCentreHz = 500;          // a signal that covers the tuned centre to within this much is the tuned one
constexpr double kWindowHalfHz = 40000;      // the detector looks this far either side of the tuned centre by default (an 80 kHz window)

// Cyclic-prefix correlation at one class rate: |sum over the CP window of x[n] conj(x[n-N])| / energy, folded modulo the symbol length.
struct CpStage {
    int fs = 48000, N = 2048, L = dect2::kaalm::kShortCp, T = N + L;
    bool on = false;
    dect2::RationalResampler rs;
    std::vector<cf32> x;                 // resampled samples, the last N + L of the previous call kept in front
    std::vector<cf32> tmp;
    std::vector<double> acc;             // per symbol phase: sum of the correlation coefficient
    std::vector<uint32_t> cnt;
    uint64_t pos = 0;                    // absolute index of x[0]
    std::complex<double> S{0, 0};
    double E = 0;
    // The wide classes have many times the samples to average over: a part of every window is as sure there as all of it at 48 kHz, and these classes
    // cost the most by far. skip: samples still to come before the correlation window holds only the part being heard.
    double share = 1;
    bool resting = false;
    size_t skip = 0;

    void init(int rate, double inRate) {
        fs = rate; N = (int)(2048LL * rate / 48000); L = (int)((long long)dect2::kaalm::kShortCp * rate / 48000); T = N + L;
        on = (inRate >= rate * 0.999 || rate <= 400000) && rs.configure(inRate, (double)rate);   // a class above the input rate (up to 384 kHz) is tested on the up-sampled signal: a signal clipped by a narrow radio still shows its cyclic prefix
        rs.reset();
        x.assign((size_t)(N + L), cf32(0, 0));
        pos = 0; S = {0, 0}; E = 0;
        acc.assign((size_t)T, 0.0); cnt.assign((size_t)T, 0);
        share = rate <= 192000 ? 1 : rate <= 384000 ? 0.5 : rate <= 768000 ? 0.35 : 0.3;
        resting = false; skip = 0;
    }
    void clearFold() { std::fill(acc.begin(), acc.end(), 0.0); std::fill(cnt.begin(), cnt.end(), 0u); }
    // into: how much of the estimate's window has gone by, 0 .. 1
    void feed(const cf32* iq, size_t n, double into) {
        if (!on) return;
        if (into >= share) { resting = true; return; }
        if (resting) {
            resting = false;
            rs.reset();
            x.assign((size_t)(N + L), cf32(0, 0));
            S = {0, 0}; E = 0;
            skip = (size_t)(N + 2 * L) + 64;
        }
        tmp.clear();
        rs.process(iq, n, tmp);
        const size_t keep = (size_t)(N + L), old = x.size();
        x.insert(x.end(), tmp.begin(), tmp.end());
        // x always starts with N + L samples of the past, so both ends of the window are there
        const float* v = reinterpret_cast<const float*>(x.data());
        double sr = S.real(), si = S.imag(), en = E;
        size_t ph = (size_t)((pos + old) % (uint64_t)T);
        auto add = [&](size_t i, double sign) {   // one sample and the one a symbol length before it
            const float ar = v[2 * i], ai = v[2 * i + 1], br = v[2 * (i - (size_t)N)], bi = v[2 * (i - (size_t)N) + 1];
            sr += sign * (double)(ar * br + ai * bi); si += sign * (double)(ai * br - ar * bi);
            en += sign * 0.5 * (double)(ar * ar + ai * ai + br * br + bi * bi);
        };
        for (size_t i = old; i < x.size(); i++) {
            add(i, 1);
            add(i - (size_t)L, -1);   // leaves the window: the sample L back
            if (skip) skip--;
            else if (en > 1e-12) { acc[ph] += std::min(1.0, std::sqrt(sr * sr + si * si) / en); cnt[ph]++; }
            if (++ph == (size_t)T) ph = 0;
        }
        S = {sr, si}; E = en;
        if (x.size() > 4 * keep) {   // trimmed in big steps: trimming on every call moved the whole window each time (about 100 MB/s over all classes)
            pos += x.size() - keep;
            x.erase(x.begin(), x.end() - (long)keep);
        }
    }
    // peak minus mean of the folded coefficient
    float score() const {
        double peak = 0, sum = 0;
        size_t m = 0;
        for (int k = 0; k < T; k++) {
            if (!cnt[(size_t)k]) continue;
            const double a = acc[(size_t)k] / cnt[(size_t)k];
            peak = std::max(peak, a); sum += a; m++;
        }
        return m ? (float)(peak - sum / (double)m) : 0.f;
    }
};
}  // namespace

struct WidthDetector::Impl {
    double inRate = 250000;
    CpStage st[kClasses];
    int nf = 4096;                       // spectrum FFT size
    std::vector<float> win;
    std::vector<double> psd;             // summed periodograms
    int frames = 0;
    std::vector<cf32> pend, fb;
    std::unique_ptr<dect2::Fft> fft;
    // The classes up to 192 kHz together need less than a fast radio delivers: the spectrum around the middle once, at 480 kHz or a little more, for all three.
    dect2::RationalResampler slower;
    bool slow = false;
    std::vector<cf32> few;
    double sinceEst = 0;
    WidthResult res;
    // Fading cuts notches of 20 dB and more into a wide signal, and they wander: at any one moment it looks narrower, off to one side, or like two signals.
    // The strongest every frequency has been within the last kHeld estimates shows its true edges; a gap between two stations stays a gap.
    static constexpr size_t kHeld = 12;   // 6 s
    std::deque<std::vector<double>> past;

    void configure(double r) {
        inRate = r;
        nf = 1024;
        while (nf < 32768 && r / nf > 70.0) nf <<= 1;
        win.resize((size_t)nf);
        for (int i = 0; i < nf; i++) win[(size_t)i] = (float)(0.5 - 0.5 * std::cos(2 * kPi * i / nf));
        fft = std::make_unique<dect2::Fft>(nf);
        const double less = r / std::max(1.0, std::floor(r / 480000));
        slow = less < 0.6 * r && slower.configure(r, less);
        for (int c = 0; c < kClasses; c++) st[c].init(kClassRate[c], slow && kClassRate[c] <= 192000 ? less : r);
        reset();
    }
    void reset() {
        psd.assign((size_t)nf, 0.0); frames = 0; pend.clear(); sinceEst = 0; past.clear();
        slower.reset();
        for (auto& s : st) { s.rs.reset(); s.clearFold(); }
        const uint64_t seq = res.seq;
        res = WidthResult();
        res.seq = seq + 1;
    }
    void addFrames() {
        // up to a few frames per call keep the cost low at high input rates: the average only needs a few dozen frames
        size_t at = 0;   // frames taken from the front, erased once at the end (it erased each frame separately)
        while (pend.size() - at >= (size_t)nf) {
            if (frames < 48) {
                fb.assign(pend.begin() + (long)at, pend.begin() + (long)at + nf);
                for (int i = 0; i < nf; i++) fb[(size_t)i] *= win[(size_t)i];
                fft->forward(fb.data());
                for (int i = 0; i < nf; i++) psd[(size_t)i] += (double)std::norm(fb[(size_t)i]);
                frames++;
            }
            at += (size_t)nf;
        }
        if (at) pend.erase(pend.begin(), pend.begin() + (long)at);
    }
    struct Run { double lo, hi, energy; };
    // Splits one occupied run where it looks like two signals: the deepest notch (a gap too narrow or too shallow to have split the run already) or the biggest
    // level step between the two sides, judged on the median level of 1 kHz blocks. false: it looks like one signal.
    bool splitRun(const std::vector<double>& db, const std::vector<double>& lin, double bin, const Run& r, Run& a, Run& b) const {
        constexpr double kNotchDb = 5.0, kStepDb = 6.0, kSmallStepDb = 3.0, kFlatDb = 1.5;
        const int k0 = (int)std::lround(r.lo / bin) + nf / 2, k1 = (int)std::lround(r.hi / bin) + nf / 2;
        const int blk = std::max(1, (int)std::lround(1000.0 / bin));
        const int m = (k1 - k0) / blk;
        if (m < 6 || k0 < 0 || k1 > nf) return false;
        std::vector<double> bl((size_t)m);
        for (int i = 0; i < m; i++) {
            double e = 0;
            for (int j = 0; j < blk; j++) e += lin[(size_t)(k0 + i * blk + j)];
            bl[(size_t)i] = 10 * std::log10(e / blk + 1e-30);
        }
        std::vector<double> v;
        v.reserve((size_t)m);
        auto median = [&](int from, int to) {   // blocks [from, to); nth_element, not a full sort: this runs about 2m times
            v.assign(bl.begin() + from, bl.begin() + to);
            std::nth_element(v.begin(), v.begin() + (long)(v.size() / 2), v.end());
            return v[v.size() / 2];
        };
        double best = 0;
        int cutLo = -1, cutHi = -1;   // the blocks of the left part end at cutLo, the right part starts at cutHi
        // A smaller step counts when both sides are level in themselves (two signals of different strength: each is flat; one signal in a fading channel is not).
        auto level = [&](int from, int to, double med) {
            for (int i = from; i < to; i++) if (std::fabs(bl[(size_t)i] - med) > kFlatDb) return false;
            return to - from >= 2;
        };
        for (int s = 2; s <= m - 2; s++) {
            const double ml = median(0, s), mr = median(s, m), step = std::fabs(ml - mr);
            if (step <= best) continue;
            // the block at the cut may hold the gap between the two: it is left out of the level test
            if (step >= kStepDb || (step >= kSmallStepDb && level(0, s - 1, ml) && level(s + 1, m, mr))) { best = step; cutLo = cutHi = s; }
        }
        for (int j = 2; j <= m - 3; j++) {
            const double depth = std::min(median(0, j), median(j + 1, m)) - bl[(size_t)j];
            if (depth >= kNotchDb && depth > best) { best = depth; cutLo = j; cutHi = j + 1; }
        }
        if (cutLo < 0) {
            // A gap narrower than the 1 kHz blocks (two stations a kHz apart): the lowest point of the smoothed spectrum well inside the run, when it lies
            // this far under the run's usual level. The two parts end where the spectrum is back within 3 dB of that level.
            constexpr double kGapDb = 8.0;
            const double med = median(0, m);
            int kmin = -1;
            for (int k = k0 + 2 * blk; k < k1 - 2 * blk; k++)
                if (kmin < 0 || db[(size_t)k] < db[(size_t)kmin]) kmin = k;
            if (kmin < 0 || med - db[(size_t)kmin] < kGapDb) return false;
            int cl = kmin, cr = kmin;
            while (cl > k0 && db[(size_t)cl] < med - 3.0) cl--;
            while (cr < k1 - 1 && db[(size_t)cr] < med - 3.0) cr++;
            auto bins = [&](int from, int to, Run& o) {
                o.lo = ((double)from - nf / 2) * bin; o.hi = ((double)to - nf / 2) * bin; o.energy = 0;
                for (int k = from; k < to; k++) o.energy += lin[(size_t)k];
            };
            bins(k0, cl + 1, a);
            bins(cr, k1, b);
            return a.hi - a.lo >= kMinWidthHz && b.hi - b.lo >= kMinWidthHz;
        }
        auto part = [&](int from, int to, Run& o) {
            o.lo = ((double)(k0 + from * blk) - nf / 2) * bin; o.hi = ((double)(k0 + to * blk) - nf / 2) * bin; o.energy = 0;
            for (int k = k0 + from * blk; k < k0 + to * blk; k++) o.energy += lin[(size_t)k];
        };
        part(0, cutLo, a);
        part(cutHi, m, b);
        return true;
    }
    // occupied runs of the averaged spectrum, strongest first (frequencies relative to the tuned centre); `subs` (optional) gets the two parts of every run that
    // looks like two signals side by side, strongest first
    std::vector<Run> runs(const std::vector<double>& power, std::vector<Run>* subs = nullptr) const {
        std::vector<Run> out;
        if (power.empty()) return out;
        const double bin = inRate / nf;
        const int sw = std::max(1, (int)std::lround(300.0 / bin)) | 1;   // moving average of about 300 Hz
        std::vector<double> lin((size_t)nf), sm((size_t)nf), db((size_t)nf);
        for (int k = 0; k < nf; k++) lin[(size_t)k] = power[(size_t)((k + nf / 2) % nf)];   // index 0 = -rate/2
        for (int k = 0; k < nf; k++) {
            double s = 0; int c = 0;
            for (int d = -sw / 2; d <= sw / 2; d++) { const int j = k + d; if (j >= 0 && j < nf) { s += lin[(size_t)j]; c++; } }
            sm[(size_t)k] = s / c;
            db[(size_t)k] = 10 * std::log10(sm[(size_t)k] + 1e-30);
        }
        std::vector<double> sorted(db);
        std::sort(sorted.begin(), sorted.end());
        const double floorDb = sorted[(size_t)(0.15 * nf)];
        if (sorted.back() - floorDb < kMinPeakDb) return out;
        // Only signals that reach into the default window around the tuned centre count (a neighbouring station further out is ignored); a signal that
        // starts inside the window and runs past its edge is measured to its real end, up to the whole span.
        const double winLo = -kWindowHalfHz, winHi = kWindowHalfHz;
        const int gap = std::max(1, (int)std::lround(1500.0 / bin));   // holes up to 1.5 kHz stay inside one signal
        // 1. coarse runs: everything a few dB above the noise floor
        const double thr0 = floorDb + kEdgeDb;
        struct Coarse { int lo, hi; };
        std::vector<Coarse> coarse;
        for (int k = 0; k < nf;) {
            if (db[(size_t)k] <= thr0) { k++; continue; }
            int hi = k, miss = 0;
            for (int j = k; j < nf && miss <= gap; j++) { if (db[(size_t)j] > thr0) { hi = j; miss = 0; } else miss++; }
            coarse.push_back({k, hi});
            k = hi + 1;
        }
        // 2. each coarse run is judged against its OWN level (a robust high percentile, so a single spike such as the tuner's centre spike does not count):
        // a strong narrow neighbour must not hide a weaker wide signal, and the edge is a fixed step below the in-band level, not far down the skirts.
        auto onCentre = [](const Run& x) { return x.lo <= kOnCentreHz && x.hi >= -kOnCentreHz; };
        // the runs of the bins [from, to], judged against the level of that stretch; `covered` gets the bins they took
        auto fine = [&](int from, int to, std::vector<std::pair<int, int>>& covered) {
            std::vector<double> v(db.begin() + from, db.begin() + to + 1);
            std::sort(v.begin(), v.end());
            const double ref = v[(size_t)(0.8 * (double)(v.size() - 1))];
            if (ref - floorDb < kMinPeakDb) return;   // a weak bump in the noise is not a signal
            const double thr = std::max(thr0, ref - kBandEdgeDb);
            for (int k = from; k <= to;) {
                if (db[(size_t)k] <= thr) { k++; continue; }
                int lo = k, hi = k, miss = 0;
                double en = 0;
                for (int j = k; j <= to && miss <= gap; j++) {
                    if (db[(size_t)j] > thr) { hi = j; miss = 0; en += lin[(size_t)j]; } else miss++;
                }
                Run r;
                r.lo = ((double)lo - nf / 2) * bin; r.hi = ((double)hi + 1 - nf / 2) * bin; r.energy = en;
                if (r.hi - r.lo >= kMinWidthHz && r.hi >= winLo && r.lo <= winHi) { out.push_back(r); covered.push_back({lo, hi}); }
                k = hi + 1;
            }
        };
        for (const Coarse& c : coarse) {
            const double cLo = ((double)c.lo - nf / 2) * bin, cHi = ((double)c.hi + 1 - nf / 2) * bin;
            if (cHi < winLo || cLo > winHi) continue;
            std::vector<std::pair<int, int>> covered, more;
            fine(c.lo, c.hi, covered);
            // A neighbour well above the tuned station sets the level of their common run, and the tuned station falls under its edge threshold: the stretch
            // around the tuned centre that no run took is judged again, against its own level.
            const int kc = nf / 2;
            if (kc < c.lo || kc > c.hi || covered.empty()) continue;
            int lo = c.lo, hi = c.hi;
            bool inside = false;
            for (const auto& cv : covered) {
                if (cv.first <= kc && cv.second >= kc) inside = true;
                if (cv.second < kc) lo = std::max(lo, cv.second + 1);
                if (cv.first > kc) hi = std::min(hi, cv.first - 1);
            }
            if (!inside && hi > lo) fine(lo, hi, more);
        }
        std::sort(out.begin(), out.end(), [](const Run& a, const Run& b) { return a.energy > b.energy; });
        for (size_t i = 2; i < out.size(); i++) if (onCentre(out[i])) { std::swap(out[1], out[i]); break; }   // the run on the tuned centre is never dropped
        if (out.size() > 2) out.resize(2);
        if (subs)
            for (const Run& r : out) {
                Run a, b;
                if (!splitRun(db, lin, bin, r, a, b)) continue;
                subs->push_back(a); subs->push_back(b);
            }
        if (subs) std::sort(subs->begin(), subs->end(), [](const Run& x, const Run& y) { return x.energy > y.energy; });
        return out;
    }
    // Whether a good part of the remembered band has been nothing but noise in both of the last two estimates. A fade leaves more than that behind in a signal
    // that stands well out of the noise; one that does not is left alone.
    bool gone(const std::vector<Run>& rs, const std::vector<double>& a, const std::vector<double>& b) const {
        if (rs.empty()) return false;
        const double bin = inRate / nf;
        std::vector<double> v(a);
        std::nth_element(v.begin(), v.begin() + (long)(0.15 * nf), v.end());
        const double quiet = v[(size_t)(0.15 * nf)] * 2.2;
        const int lo = (int)std::ceil(rs[0].lo / bin), hi = (int)std::floor(rs[0].hi / bin), blk = std::max(1, (int)std::lround(1000.0 / bin));
        int dead = 0, all = 0;
        for (int k = lo; k + blk <= hi; k += blk) {
            double x = 0, y = 0;
            for (int j = k; j < k + blk; j++) { const size_t i = (size_t)((j + nf) % nf); x += a[i]; y += b[i]; }
            all++;
            dead += x < quiet * blk && y < quiet * blk;
        }
        return all >= 4 && dead * 4 >= all;
    }
    void estimate() {
        WidthResult r;
        r.seq = res.seq + 1;
        for (int c = 0; c < kClasses; c++) {
            r.cpScore[c] = st[c].on ? st[c].score() : 0.f;
            r.classFound[c] = r.cpScore[c] >= kCpThreshold;
            st[c].clearFold();
        }
        std::vector<double> now, held;
        if (frames > 0) {
            now = psd;
            for (double& v : now) v /= frames;
            past.push_back(now);
            if (past.size() > kHeld) past.pop_front();
            held = now;
            for (const auto& p : past) for (size_t k = 0; k < held.size(); k++) held[k] = std::max(held[k], p[k]);
        }
        std::vector<Run> subs, subsNow;
        std::vector<Run> rs = runs(held, &subs);
        std::vector<Run> rsNow = past.size() > 1 ? runs(now, &subsNow) : std::vector<Run>();
        if (past.size() > 2 && gone(rs, now, past[past.size() - 2])) {   // not fading: the station sends something else now
            past.erase(past.begin(), past.end() - 2);
            held = now;
            for (size_t k = 0; k < held.size(); k++) held[k] = std::max(held[k], past[0][k]);
            subs.clear();
            rs = runs(held, &subs);
        }
        if (rs.empty() && !rsNow.empty()) { rs = rsNow; subs = subsNow; }   // a weak signal: the held noise can hide it
        // The radio is tuned to a station: of two signals in the window the one on the tuned centre is the one meant, however strong the other is (a stronger
        // neighbour took the width, the centre and with them the receivers). Only when nothing lies on the centre does the strongest count.
        auto onCentre = [](const Run& x) { return x.lo <= kOnCentreHz && x.hi >= -kOnCentreHz; };
        auto centreFirst = [&](std::vector<Run>& v) { std::stable_sort(v.begin(), v.end(), [&](const Run& x, const Run& y) { return onCentre(x) && !onCentre(y); }); };
        centreFirst(rs);
        centreFirst(subs);
        const bool any = !rs.empty();
        const Run whole = any ? rs[0] : Run{};
        if (any) r.wholeCentreHz = 0.5 * (whole.lo + whole.hi);
        // a run that is really two signals: its part on the centre is the signal, not the pair
        if (!rs.empty() && !subs.empty() && onCentre(subs[0]) && subs[0].lo >= rs[0].lo - 1 && subs[0].hi <= rs[0].hi + 1) rs.insert(rs.begin(), subs[0]);
        if (!rs.empty()) { r.widthHz = rs[0].hi - rs[0].lo; r.centreHz = 0.5 * (rs[0].hi + rs[0].lo); r.fillsSpan = r.widthHz >= kFillsSpan * inRate; }
        const bool anyClass = std::any_of(r.classFound, r.classFound + kClasses, [](bool b) { return b; });
        // a signal that fills the span leaves no noise floor to measure its edges against: the cyclic prefix still shows it, and no band can be bounded
        if (anyClass && rs.empty()) r.fillsSpan = true;
        if (anyClass && !rs.empty()) {
            auto add = [&](double widthHz, size_t cap) {
                for (ProfileId id : WidthDetector::match(widthHz, r.classFound, cap))
                    if (std::find(r.candidates.begin(), r.candidates.end(), id) == r.candidates.end()) r.candidates.push_back(id);
            };
            add(rs[0].hi - rs[0].lo, 8);   // the strongest signal in the window first
            add(whole.hi - whole.lo, 4);
            // A strong neighbour inside the window, or two signals the spectrum merges into one wide run, must not hide the wanted one: the parts of a run that
            // looks like two signals and the second run come next (a receiver for a neighbour that is not on the tuned centre simply never locks and is dropped).
            for (const Run& sb : subs) if (sb.hi - sb.lo >= kMinWidthHz) add(sb.hi - sb.lo, 4);
            if (rs.size() > 1) add(rs[1].hi - rs[1].lo, 4);
            // and what it looks like right now: the station may have changed its signal within those seconds
            for (size_t i = 0; i < rsNow.size(); i++) add(rsNow[i].hi - rsNow[i].lo, i ? 4 : 8);
            for (const Run& sb : subsNow) if (sb.hi - sb.lo >= kMinWidthHz) add(sb.hi - sb.lo, 4);
        }
        std::fill(psd.begin(), psd.end(), 0.0); frames = 0;
        res = std::move(r);
    }
};

WidthDetector::WidthDetector() : p_(new Impl) { p_->configure(250000); }
WidthDetector::~WidthDetector() = default;
void WidthDetector::configure(double r) { p_->configure(r > 1000 ? r : 250000); }
void WidthDetector::reset() { p_->reset(); }
const WidthResult& WidthDetector::result() const { return p_->res; }

void WidthDetector::feed(const cf32* iq, size_t n) {
    Impl& m = *p_;
    if (m.slow) { m.few.clear(); m.slower.process(iq, n, m.few); }
    for (int c = 0; c < kClasses; c++) {
        const bool f = m.slow && kClassRate[c] <= 192000;
        m.st[c].feed(f ? m.few.data() : iq, f ? m.few.size() : n, m.sinceEst / kWindowSeconds);
    }
    // the spectrum: keep only what the next frames need
    if (m.frames < 48) {
        m.pend.insert(m.pend.end(), iq, iq + n);
        m.addFrames();
    } else {
        m.pend.clear();
    }
    m.sinceEst += (double)n / m.inRate;
    if (m.sinceEst >= kWindowSeconds) { m.sinceEst = 0; m.estimate(); }
}

int WidthDetector::classOf(int sampleRate) {
    int c = 0;
    while (c < kClasses - 1 && kClassRate[c] < sampleRate) c++;
    return c;
}

std::vector<ProfileId> WidthDetector::match(double widthHz, const bool classFound[kClasses], size_t maxCount) {
    struct C { ProfileId id; double d; };
    std::vector<C> c, levels;
    if (!(widthHz > 0)) return {};   // no width measured: no candidate
    auto off = [&](double w, int sampleRate) {   // how far from the measured width, < 0: too far, or its class is not there
        const double d = std::fabs(w - widthHz);
        return classFound[classOf(sampleRate)] && d <= std::max(1500.0, 0.10 * w) ? d : -1.0;
    };
    for (int stations = 1; stations <= dect2::kaalm::kMaxVariantStations; stations++)
        for (ProfileId id : dect2::kaalm::profileList(stations)) {
            const auto& p = dect2::kaalm::profileById(id);
            if (!p.available) continue;
            const double d = off(p.widthHz(), p.sampleRate);
            if (d >= 0) c.push_back({id, d});
            if (p.variant != dect2::kaalm::SignalVariant::Strong) continue;
            double best = -1;   // one receiver finds every protection level of its rate: the strong signal's
            for (const auto& l : dect2::kaalm::protectionLevels(id)) { const double e = off(l.widthHz, l.sampleRate); if (e >= 0 && (best < 0 || e < best)) best = e; }
            for (const auto& l : dect2::kaalm::backupLevels(id)) { const double e = off(l.widthHz, l.sampleRate); if (e >= 0 && (best < 0 || e < best)) best = e; }
            for (const auto& l : dect2::kaalm::poolLevels(id)) { const double e = off(l.widthHz, l.sampleRate); if (e >= 0 && (best < 0 || e < best)) best = e; }
            if (best >= 0) levels.push_back({id, best});
        }
    auto nearer = [](const C& a, const C& b) { return a.d < b.d; };
    std::sort(c.begin(), c.end(), nearer);
    std::sort(levels.begin(), levels.end(), nearer);
    std::vector<ProfileId> out;
    for (size_t i = 0; i < c.size() && i < maxCount; i++) out.push_back(c[i].id);
    // Narrow widths are crowded (up to 8 profiles within 1.5 kHz): the levels come on top of maxCount, or they would push out signals found until now.
    for (const C& l : levels) if (std::find(out.begin(), out.end(), l.id) == out.end()) out.push_back(l.id);
    return out;
}

}  // namespace kaalapp
