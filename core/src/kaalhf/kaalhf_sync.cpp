// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KAAL-HF receiver front: V start detection, speed from the buzz, crackle tracking.
#include "dect2/kaalhf/kaalhf.h"
#include <algorithm>
#include <cmath>

namespace dect2::kaalhf {

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double kToneWeight = 0.3;

// Normalised correlation score of template t at x[pos]: |sum x conj(t)|^2 / (sum |x|^2 * mean |t|^2); noise alone ~1, a clean match = len.
float corrScore(const std::vector<cf>& x, long pos, const std::vector<cf>& t, cf* c = nullptr) {
    if (pos < 0 || pos + (long)t.size() > (long)x.size()) return 0.f;
    cf acc(0, 0);
    double e = 0, et = 0;
    for (size_t n = 0; n < t.size(); n++) {
        acc += x[pos + n] * std::conj(t[n]);
        e += std::norm(x[pos + n]);
        et += std::norm(t[n]);
    }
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
    const double toneF = kToneHz - kCentreHz;
    const int maxShift = (int)std::ceil(110.0 / kSweepRate * kFs);   // +-100 Hz moves each sweep peak by up to ~11.5 samples
    if (x.size() < (size_t)kVLen + 2 * maxShift) return std::nullopt;

    auto evaluate = [&](long td) -> std::optional<VDetect> {
        const float sd = corrScore(x, td, dn);
        if (sd < minPart) return std::nullopt;
        long tu = -1;
        float su = 0;
        for (long t = td + kVPart - 2 * maxShift - 1; t <= td + kVPart + 2 * maxShift + 1; t++) {
            const float s = corrScore(x, t, up);
            if (s > su) { su = s; tu = t; }
        }
        if (su < minPart) return std::nullopt;
        auto mag = [&](long p, const std::vector<cf>& t) { return std::sqrt((double)corrScore(x, p, t)); };
        const double fd = td + parabola(mag(td - 1, dn), mag(td, dn), mag(td + 1, dn));
        const double fu = tu + parabola(mag(tu - 1, up), mag(tu, up), mag(tu + 1, up)) - kVPart;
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
        if (corrScore(x, td, dn) < minPart) continue;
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
    const int maxSlot = (int)((x.size() - v_.startSample - kVLen) / kSlot) + 1;
    if ((int)sched_.size() < maxSlot) sched_ = crackleSchedule(s_, maxSlot + 32);
    std::vector<CrackleResult> res;
    while (next_ < sched_.size()) {
        const int slot = sched_[next_];
        const double st = slotStart(slot);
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
