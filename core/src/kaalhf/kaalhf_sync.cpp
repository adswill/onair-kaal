// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// KAAL-HF receiver front: V start detection, speed from the buzz, crackle tracking.
#include "dect2/kaalhf/kaalhf.h"
#include <algorithm>
#include <mutex>
#include <memory>
#include <cmath>

namespace dect2::kaalhf {

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double kToneWeight = 0.3;

// Normalised correlation score of template t at x[pos]: |sum x conj(t)|^2 / (sum |x|^2 * mean |t|^2); noise alone ~1, a clean match = len.
double templateEnergy(const std::vector<cf>& t) {
    double et = 0;
    for (size_t n = 0; n < t.size(); n++) et += std::norm(t[n]);
    return et;
}
float corrScore(const std::vector<cf>& x, long pos, const std::vector<cf>& t, double et, cf* c = nullptr) {
    if (pos < 0 || pos + (long)t.size() > (long)x.size()) return 0.f;
    // real arithmetic on the interleaved floats, four independent sums per quantity so that it vectorises
    const float* __restrict xp = reinterpret_cast<const float*>(x.data() + pos);
    const float* __restrict tp = reinterpret_cast<const float*>(t.data());
    const size_t len = t.size();
    float ar[4] = {0, 0, 0, 0}, ai[4] = {0, 0, 0, 0}, en[4] = {0, 0, 0, 0};
    size_t n = 0;
    for (; n + 4 <= len; n += 4) {
        for (int l = 0; l < 4; l++) {
            const float xr = xp[2 * (n + l)], xi = xp[2 * (n + l) + 1], tr = tp[2 * (n + l)], ti = tp[2 * (n + l) + 1];
            ar[l] += xr * tr + xi * ti;
            ai[l] += xi * tr - xr * ti;
            en[l] += xr * xr + xi * xi;
        }
    }
    for (; n < len; n++) {
        const float xr = xp[2 * n], xi = xp[2 * n + 1], tr = tp[2 * n], ti = tp[2 * n + 1];
        ar[0] += xr * tr + xi * ti; ai[0] += xi * tr - xr * ti; en[0] += xr * xr + xi * xi;
    }
    const cf acc((ar[0] + ar[1]) + (ar[2] + ar[3]), (ai[0] + ai[1]) + (ai[2] + ai[3]));
    const double e = (double)((en[0] + en[1]) + (en[2] + en[3]));
    if (c) *c = acc;
    return e > 0 ? (float)(std::norm(acc) / (e * et / t.size())) : 0.f;
}

// Peak position refinement from three magnitudes.
double parabola(double ym, double y0, double yp) {
    const double den = ym - 2 * y0 + yp;
    return den < 0 ? std::clamp(0.5 * (ym - yp) / den, -0.5, 0.5) : 0.0;
}
}  // namespace

std::optional<VDetect> KaalHfSync::findStart(const std::vector<cf>& x, size_t from) const {
    static const std::vector<cf> dn = vDownSweep(), up = vUpSweep(), tone = vTone();
    static const double etDn = templateEnergy(dn), etUp = templateEnergy(up);
    const double toneF = kToneHz - kCentreHz;
    const int maxShift = (int)std::ceil(110.0 / kSweepRate * kFs);   // +-100 Hz moves each sweep peak by up to ~11.5 samples
    if (x.size() < (size_t)kVLen + 2 * maxShift) return std::nullopt;

    auto evaluate = [&](long td) -> std::optional<VDetect> {
        const float sd = corrScore(x, td, dn, etDn);
        if (sd < minPart) return std::nullopt;
        long tu = -1;
        float su = 0;
        for (long t = td + kVPart - 2 * maxShift - 1; t <= td + kVPart + 2 * maxShift + 1; t++) {
            const float s = corrScore(x, t, up, etUp);
            if (s > su) { su = s; tu = t; }
        }
        if (su < minPart) return std::nullopt;
        auto mag = [&](long p, const std::vector<cf>& t, double et) { return std::sqrt((double)corrScore(x, p, t, et)); };
        const double fd = td + parabola(mag(td - 1, dn, etDn), mag(td, dn, etDn), mag(td + 1, dn, etDn));
        const double fu = tu + parabola(mag(tu - 1, up, etUp), mag(tu, up, etUp), mag(tu + 1, up, etUp)) - kVPart;
        VDetect v;
        v.startSample = 0.5 * (fd + fu);
        double off = 0.5 * (fd - fu) / kFs * kSweepRate;
        // fine offset: the tone's phase change between its halves
        const long tp = (long)std::lround(v.startSample) + 2 * kVPart;
        if (tp < 0 || tp + kVPart > (long)x.size()) return std::nullopt;
        cf z[2] = {cf(0, 0), cf(0, 0)};
        double e = 0;
        for (int n = 0; n < kVPart; n++) {
            const double ph = -2 * kPi * (toneF + off) * n / kFs;
            z[n / (kVPart / 2)] += x[tp + n] * cf((float)std::cos(ph), (float)std::sin(ph));
            e += std::norm(x[tp + n]);
        }
        const float st = e > 0 ? (float)(std::norm(z[0] + z[1]) / e) : 0.f;
        if (st < minPart) return std::nullopt;
        v.sweepOffsetHz = off;
        // at -12 dB the sweeps give ~0.8 Hz rms, the tone ~1.3 Hz: weight the tone's correction by inverse variance
        off += kToneWeight * std::arg(z[1] * std::conj(z[0])) / (2 * kPi * (kVPart / 2) / kFs);
        v.offsetHz = off;
        v.scoreDown = sd; v.scoreUp = su; v.scoreTone = st;
        if (v.score() < minScore) return std::nullopt;
        return v;
    };

    const long last = (long)x.size() - kVLen - 2 * maxShift - 2;
    for (long td = (long)from; td <= last; td++) {
        if (corrScore(x, td, dn, etDn) < minPart) continue;
        auto best = evaluate(td);
        if (!best) continue;
        // keep the strongest candidate near the first one
        for (long t = td + 1; t <= std::min(last, td + 2 * maxShift + 4); t++) {
            auto v = evaluate(t);
            if (v && v->score() > best->score()) best = v;
        }
        return best;
    }
    return std::nullopt;
}

namespace {
// Chirp score for a crackle chirp starting at each sample of x[from, to): matched-filter power over the power in the silences
// around it (noise ~1), capped so that one strong hit cannot decide alone.
constexpr float kCrackleCap = 20.f;
std::vector<float> crackleScores(const std::vector<cf>& x, long from, long to) {
    static const std::vector<cf> chirp = crackleChirp();
    const long n = std::max(0L, to - from), size = (long)x.size();
    std::vector<double> cum((size_t)n + 2 * kSlot + 1, 0.0);      // power, cum[i] = sum of x[from - kSlot .. from - kSlot + i)
    for (size_t i = 0; i + 1 < cum.size(); i++) {
        const long p = from - kSlot + (long)i;
        cum[i + 1] = cum[i] + (p >= 0 && p < size ? std::norm(x[p]) : 0.f);
    }
    std::vector<float> z((size_t)n, 0.f);
    for (long i = 0; i < n; i++) {
        const long p = from + i, c = i + kSlot;
        if (p < 22 || p + 33 > size) continue;
        cf acc(0, 0);
        for (int m = 0; m < kCrackleLen; m++) acc += x[p + m] * std::conj(chirp[m]);
        const double nv = (cum[c - 4] - cum[c - 22] + cum[c + 33] - cum[c + 21]) / 30.0;   // clear of a 2 ms echo
        z[i] = (float)std::min<double>(kCrackleCap, std::norm(acc) / (kCrackleLen * std::max(nv, 1e-12)));
    }
    return z;
}
void meanStd(const std::vector<float>& z, double& mu, double& sd) {
    double a = 0, b = 0;
    for (float v : z) { a += v; b += (double)v * v; }
    const double n = std::max<double>(1.0, (double)z.size());
    mu = a / n;
    sd = std::sqrt(std::max(0.25, b / n - mu * mu));
}
}  // namespace

std::optional<KaalHfSync::Join> KaalHfSync::findCrackles(const std::vector<cf>& x, size_t from, size_t to, CrackleCache* cache, double base) const {
    constexpr int kMinCrackles = 8, kTop = 4, kMaxSlot = 54000;   // joins up to ~11 min into a burst
    static const std::vector<int> sched[4] = {crackleSchedule((Speed)0, kMaxSlot), crackleSchedule((Speed)1, kMaxSlot),
                                              crackleSchedule((Speed)2, kMaxSlot), crackleSchedule((Speed)3, kMaxSlot)};
    to = std::min(to, x.size());
    if (to < from + (size_t)(kMinCrackles * 8 * kSlot)) return std::nullopt;
    std::vector<float> zOwn;
    if (cache && to == x.size()) {
        // scores of a sample depend only on x[p - 22, p + 33): keep them by absolute position, compute only the new ones
        if (base < cache->base) { cache->z.clear(); cache->base = base; }
        const size_t drop = std::min(cache->z.size(), (size_t)(base - cache->base));
        cache->z.erase(cache->z.begin(), cache->z.begin() + (long)drop);
        cache->base = base;
        const size_t fin = x.size() > 32 ? x.size() - 32 : 0;   // samples p < fin have their whole neighbourhood
        if (fin > cache->z.size()) {
            const auto add = crackleScores(x, (long)cache->z.size(), (long)fin);
            cache->z.insert(cache->z.end(), add.begin(), add.end());
        }
        zOwn.assign(to - from, 0.f);
        const size_t have = std::min(cache->z.size(), to);
        if (have > from) std::copy(cache->z.begin() + (long)from, cache->z.begin() + (long)have, zOwn.begin());
    } else {
        zOwn = crackleScores(x, (long)from, (long)to);
    }
    const std::vector<float>& z = zOwn;
    double mu, sd;
    meanStd(z, mu, sd);
    const int M = (int)(z.size() / kSlot);
    // the positions inside a slot where chirps pile up
    std::vector<std::pair<double, int>> res(kSlot);
    for (int r = 0; r < kSlot; r++) {
        double e = 0;
        for (int m = 0; m < M; m++) e += z[(size_t)m * kSlot + r];
        res[r] = {e, r};
    }
    std::partial_sort(res.begin(), res.begin() + kTop, res.end(), [](auto& a, auto& b) { return a.first > b.first; });
    Join best;
    float second = 0;   // best score of any other speed or place
    std::vector<float> back(M);   // the scores of one place, last slot first
    std::vector<float> sum;       // sum[P + M - 1]: what the schedule collects when the window starts at its slot P
    // the crackles of each schedule inside the window: depends on M only, and M is the same on nearly every call
    // (one table for all threads; a per-thread one with vectors in it is freed too late on Windows when the thread ends)
    struct Counts { int M = -1; std::vector<int> count[4]; std::vector<float> invRoot[4]; };   // invRoot: 1 / sqrt(n), 0 where fewer than kMinCrackles crackles are heard
    static std::mutex& tableMu = *new std::mutex;
    static auto& last = *new std::shared_ptr<const Counts>;
    std::shared_ptr<const Counts> table;
    { std::lock_guard<std::mutex> lk(tableMu); table = last; }
    if (!table || table->M != M) {
        auto made = std::make_shared<Counts>();
        auto& countCache = made->count;
        auto& invRoot = made->invRoot;
        for (int si = 0; si < 4; si++) {
            countCache[si].assign((size_t)kMaxSlot + 2 * M, 0);
            for (int s : sched[si]) for (int P = s - M + 1; P <= s; P++) countCache[si][(size_t)(P + M - 1)]++;
            invRoot[si].assign(countCache[si].size(), 0.f);
            for (size_t k = 0; k < countCache[si].size(); k++)
                if (countCache[si][k] >= kMinCrackles) invRoot[si][k] = (float)(1.0 / std::sqrt((double)countCache[si][k]));
        }
        made->M = M;
        table = made;
        std::lock_guard<std::mutex> lk(tableMu);
        last = table;
    }
    const std::vector<int>* count = table->count;
    const std::vector<float>* invRoot = table->invRoot;
    // A score under minJoin - minJoinLead can neither be the answer nor the rival that vetoes it: leave those out before the exact arithmetic.
    const float floorScore = (minJoin - minJoinLead) * 0.99f;
    const float invSd = (float)(1.0 / sd);
    for (int q = 0; q < kTop; q++) {
        const int r = res[q].second;
        for (int m = 0; m < M; m++) back[(size_t)(M - 1 - m)] = (float)(z[(size_t)m * kSlot + r] - mu);
        for (int si = 0; si < 4; si++) {
            // a crackle in slot s is heard by the windows that start at s - M + 1 .. s: its score goes into all of their sums at once
            sum.assign((size_t)kMaxSlot + 2 * M, 0.f);
            for (int s : sched[si]) {
                float* __restrict to = &sum[(size_t)s];
                const float* __restrict bk = back.data();
                for (int j = 0; j < M; j++) to[j] += bk[j];
            }
            for (int P = -M + 1; P + M < kMaxSlot; P++) {   // body slot seen at m = 0
                const size_t k = (size_t)(P + M - 1);
                if (invRoot[si][k] == 0.f || sum[k] <= 0 || sum[k] * invRoot[si][k] * invSd < floorScore) continue;   // also covers e <= 0 and too few crackles
                const int n = count[si][k];
                const float e = sum[k];
                const float score = (float)(e / (sd * std::sqrt((double)n)));
                const double start = (double)from + r - kCrackleLead - (double)P * kSlot - kVLen;
                const bool other = best.speed != (Speed)si || std::fabs(start - best.startSample) > 4;
                if (score <= best.score) { if (other) second = std::max(second, score); continue; }
                if (other) second = best.score;
                {
                    best.score = score;
                    best.speed = (Speed)si;
                    best.startSample = start;
                }
            }
        }
    }
    if (best.score < minJoin || best.score < second + minJoinLead) return std::nullopt;   // two that close: wait for more crackles
    return best;
}

float KaalHfSync::crackleScore(const std::vector<cf>& x, const VDetect& v, Speed s, double seconds, int& shift) const {
    constexpr int R = 14;
    const long c0 = std::lround(v.startSample) + kVLen + kCrackleLead;
    const long len = std::min<long>((long)(seconds * kFs), (long)x.size() - c0 - R - 34);
    shift = 0;
    if (len < kSlot) return 0.f;
    const auto z = crackleScores(x, c0 - R, c0 + len + R + 1);
    double mu, sd;
    meanStd(z, mu, sd);
    const auto sc = crackleSchedule(s, (int)(len / kSlot) + 1);
    float best = -1e9f;
    for (int d = -R; d <= R; d++) {
        double e = 0;
        for (int c : sc) e += z[(size_t)(c * kSlot + R + d)] - mu;
        const float score = (float)(e / (sd * std::sqrt((double)sc.size())));
        if (score > best) { best = score; shift = d; }
    }
    return best;
}

Speed KaalHfSync::identifySpeed(const std::vector<cf>& x, const VDetect& v, float* scores, double seconds) const {
    float sc[4];
    Speed s = identifyOnce(x, v, sc, seconds);
    float second = -2.f;
    for (int i = 0; i < 4; i++) if (i != (int)s) second = std::max(second, sc[i]);
    const long avail = (long)x.size() - (long)std::lround(v.startSample) - kVLen;
    if (sc[(int)s] - second < 0.03f && avail > (long)(seconds * kFs) + kSlot) s = identifyOnce(x, v, sc, 4 * seconds);
    if (scores) std::copy(sc, sc + 4, scores);
    return s;
}

Speed KaalHfSync::identifyOnce(const std::vector<cf>& x, const VDetect& v, float* scores, double seconds) const {
    const long t0 = (long)std::lround(v.startSample);
    const long body = t0 + kVLen;
    const long len = std::min<long>((long)(seconds * kFs), (long)x.size() - body);
    float best = -2.f;
    Speed bs = Speed::Weak;
    for (int si = 0; si < 4; si++) {
        const Speed s = (Speed)si;
        const auto sched = crackleSchedule(s, (int)(len / kSlot) + 2);
        std::vector<char> crackle((size_t)(len / kSlot) + 2, 0);
        for (int c : sched) crackle[c] = 1;
        double sp = 0, sr = 0, spp = 0, srr = 0, spr = 0, cnt = 0;
        for (long n = 0; n < len; n++) {
            if (crackle[n / kSlot]) continue;
            const double p = std::norm(x[body + n]);
            const double g = buzzGain(s, (double)(n + kVLen) / kFs);
            const double r = g * g;
            sp += p; sr += r; spp += p * p; srr += r * r; spr += p * r; cnt++;
        }
        float rho = -1.f;
        if (cnt > 1) {
            const double cov = spr - sp * sr / cnt, vp = spp - sp * sp / cnt, vr = srr - sr * sr / cnt;
            if (vp > 0 && vr > 0) rho = (float)(cov / std::sqrt(vp * vr));
        }
        if (scores) scores[si] = rho;
        if (rho > best) { best = rho; bs = s; }
    }
    return bs;
}

CrackleTracker::CrackleTracker(Speed s, const VDetect& v, double forget) : s_(s), v_(v), lambda_(forget) {}

double CrackleTracker::slotStart(int slot) const {
    const double nominal = v_.startSample + kVLen + (double)slot * kSlot;
    return nominal + a_ + b_ * (nominal - v_.startSample);
}

std::vector<CrackleResult> CrackleTracker::run(const std::vector<cf>& x) {
    static const std::vector<cf> chirp = crackleChirp();
    const int maxSlot = (int)(((double)x.size() - v_.startSample - kVLen) / kSlot) + 1;
    if ((int)sched_.size() < maxSlot) sched_ = crackleSchedule(s_, maxSlot + 32);
    std::vector<CrackleResult> res;
    while (next_ < sched_.size()) {
        const int slot = sched_[next_];
        const double st = slotStart(slot);
        if (st < 1) { next_++; continue; }   // joined mid-burst: before the samples kept
        const int win = misses_ >= 2 ? 15 : 4;
        if (st + kSlot + win + 1 >= (double)x.size()) break;
        next_++;
        CrackleResult r;
        r.slot = slot;
        // noise floor from the silences (a few samples kept clear of the edges)
        const long s0 = (long)std::lround(st);
        double e = 0;
        int ne = 0;
        for (int i = 4; i < kCrackleLead - 4; i++) if (s0 + i >= 0) { e += std::norm(x[s0 + i]); ne++; }
        for (int i = kCrackleLead + kCrackleLen + 4; i < kSlot - 3; i++) if (s0 + i >= 0) { e += std::norm(x[s0 + i]); ne++; }
        r.noisePower = ne ? (float)(e / ne) : 0.f;
        const double nv = std::max(1e-12, (double)r.noisePower);
        const double expect = st + kCrackleLead;
        const long c0 = (long)std::lround(expect);
        std::vector<double> sc(2 * win + 1, 0.0);
        int bi = 0;
        for (int i = -win; i <= win; i++) {
            const long p = c0 + i;
            if (p < 0 || p + kCrackleLen > (long)x.size()) continue;
            cf acc(0, 0);
            for (int n = 0; n < kCrackleLen; n++) acc += x[p + n] * std::conj(chirp[n]);
            sc[i + win] = std::norm(acc) / (kCrackleLen * nv);
            if (sc[i + win] > sc[bi]) bi = i + win;
        }
        r.score = (float)sc[bi];
        const double nominal = v_.startSample + kVLen + (double)slot * kSlot + kCrackleLead;
        if (r.score >= 8.f) {
            // energy-weighted centre of the peak
            double sw = 0, swx = 0;
            for (int j = std::max(0, bi - 1); j <= std::min(2 * win, bi + 1); j++) {
                const double w = std::max(0.0, sc[j] - 1.0);
                sw += w; swx += w * (c0 - win + j);
            }
            const double pos = swx / sw;
            r.found = true;
            r.errorSamples = pos - nominal;
            const double xx = nominal - v_.startSample;
            const double w = r.score - 1.0;
            S0_ = lambda_ * S0_ + w; S1_ = lambda_ * S1_ + w * xx; S2_ = lambda_ * S2_ + w * xx * xx;
            Sy_ = lambda_ * Sy_ + w * r.errorSamples; Sxy_ = lambda_ * Sxy_ + w * xx * r.errorSamples;
            const double det = S0_ * S2_ - S1_ * S1_;
            if (det > 1e-6 * S0_ * S2_ && det > 0) {
                b_ = (S0_ * Sxy_ - S1_ * Sy_) / det;
                a_ = (Sy_ - b_ * S1_) / S0_;
            } else {
                a_ = Sy_ / S0_ - b_ * S1_ / S0_;
            }
            misses_ = 0;
        } else {
            r.errorSamples = expect - nominal;
            misses_++;
        }
        res.push_back(r);
    }
    return res;
}

}  // namespace dect2::kaalhf
