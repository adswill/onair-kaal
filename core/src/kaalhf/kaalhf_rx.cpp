// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KAAL-HF receiver: streaming decimation, burst start, speed, clock tracking, demodulation of all four speeds, LDPC, frames.
#include "dect2/kaalhf/kaalhf.h"
#include "dect2/kaalm/ldpc_long.h"
#include "dect2/kaalm/ofdm.h"
#include <algorithm>
#include <array>
#include <cmath>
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
    int bursts = 0;
    bool flushing = false;

    enum class St { Search, Speed, Data } st = St::Search;
    size_t searchFrom = 0;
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
    int cw = 0, dStart = 0, fails = 0;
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
        searchFrom -= std::min(searchFrom, keepFrom);
    }

    void startBurst(const VDetect& d) {
        const size_t keep = (size_t)std::max(0.0, d.startSample - 64);
        trimTo(keep);
        v = d;
        v.startSample -= (double)keep;
        st = St::Speed;
    }

    void endBurst(double atSample) {
        st = St::Search;
        tracker.reset();
        searchFrom = (size_t)std::max(0.0, std::min(atSample, (double)x.size()));
        fails = 0;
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
                    trimTo(searchFrom > 64 ? searchFrom - 64 : 0);
                    return;
                }
                startBurst(*d);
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
                s = sp;
                freqHz = v.offsetHz;
                sched.clear();
                bodyOfData.clear();
                if (s != Speed::VeryWeak) tracker = std::make_unique<CrackleTracker>(s, v);
                vwNext = 0; vwS0 = vwS1 = vwS2 = vwSy = vwSxy = vwA = vwB = 0;
                cw = 0; dStart = 0; fails = 0;
                pairSum.clear();
                bursts++;
                st = St::Data;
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
            vwNext += kVwGroup;
        }
    }

    // Decodes the next codeword if its samples are in. Returns false when it must wait for more input (or the burst ended
    // and nothing more is to be done right now).
    bool dataStep() {
        if (s == Speed::VeryWeak) vwTrack(); else tracker->run(x);
        const auto& c = code(s);
        const int n = c.n();
        std::vector<float> stream(n, 0.f);
        int dEnd;
        bool present = true;
        float snr = 0;
        if (s == Speed::VeryWeak) {
            dEnd = dStart + 4 * kVwSpecks;
            const double endPos = slotStart(bodyOf(dEnd - 1)) + kSlot;
            const double readyPos = endPos + (flushing ? 0 : (kVwGroup * 14) * kSlot);   // the next crackle group too
            if (endPos + 2 > (double)x.size()) { if (flushing) endBurst(x.size()); return flushing ? true : false; }
            if (readyPos > (double)x.size() && !flushing) return false;
            if (flushing) vwTrack();
            present = demodVw(stream, snr);
        } else {
            std::vector<std::pair<int, int>> cells;   // (d, k) in code-cell order
            const int bps = params(s).bitsPerCell, nc = n / bps;
            int d = dStart;
            while ((int)cells.size() < nc) {
                for (int k = 0; k < kCarriers; k++)
                    if (!isPilot(s, k, d) && cellOn(s, k, d) && (int)cells.size() < nc) cells.emplace_back(d, k);
                d++;
            }
            dEnd = d;
            const double endPos = slotStart(bodyOf(dEnd - 1)) + kSlot;
            const double readyPos = slotStart(bodyOf(dEnd + 8)) + 24 * kSlot;
            if (endPos + 2 > (double)x.size()) { if (flushing) endBurst(x.size()); return flushing ? true : false; }
            if (readyPos > (double)x.size() && !flushing) return false;
            present = demodOfdm(cells, stream, snr);
        }
        // de-interleave, decode, frame
        const auto& perm = interleaver(s);
        std::vector<float> llr(n);
        for (int j = 0; j < n; j++) llr[j] = stream[perm[j]];
        std::vector<uint8_t> hard(n);
        c.decode(llr.data(), nullptr, hard.data(), 50);
        const int K = frameInfoBytes(s);
        std::vector<uint8_t> info(K, 0);
        for (int i = 0; i < c.k(); i++) info[i / 8] |= (uint8_t)(((hard[i] ^ whiten(i)) & 1) << (7 - i % 8));
        const bool ok = crc16(info.data(), K - 2) == (uint16_t)(info[K - 2] << 8 | info[K - 1]);
        const double endPos = slotStart(bodyOf(dEnd - 1)) + kSlot;
        RxFrame f;
        f.speed = s;
        f.burst = bursts;
        f.crcOk = ok;
        f.snrDb = snr;
        if (ok) {
            f.index = info[0];
            f.last = (info[1] & 0x80) != 0;
            f.payload.assign(info.begin() + 2, info.end() - 2);
            if (f.last) {
                while (!f.payload.empty() && f.payload.back() == 0) f.payload.pop_back();
                if (!f.payload.empty() && f.payload.back() == 0x80) f.payload.pop_back();
            }
            fails = 0;
            out.push_back(std::move(f));
        } else {
            fails++;
            if (present) { f.index = -1; out.push_back(std::move(f)); }
        }
        cw++;
        dStart = dEnd;
        const bool lastOk = ok && out.back().last;
        if (lastOk || (!present && fails >= 2) || fails >= 4 || cw >= kMaxFrames) {
            endBurst(endPos);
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
        const int H = 6;
        for (int sp = 0; sp < kVwSpecks; sp++) {
            double acc = 0;
            int cnt = 0;
            for (int j = std::max(0, sp - H); j <= std::min(kVwSpecks - 1, sp + H); j++)
                for (int g = 0; g < 3; g++) { acc += mx[j * 3 + g]; cnt++; }
            const double a2 = std::max(acc / cnt - sig2, 0.25 * sig2);
            const double kA = 2 * std::sqrt(a2) / sig2;
            for (int g = 0; g < 3; g++) {
                double l0[4], l1[4];
                for (int b = 0; b < 4; b++) l0[b] = l1[b] = -1e300;
                for (int dir = 0; dir < 2; dir++)
                    for (int i = 0; i < 8; i++) {
                        const double met = logI0(kA * std::sqrt((double)E[sp][dir * kCarriers + 3 * i + g]));
                        const int val = (i - specRot(s, speck0 + sp, g)) & 7;
                        const int bits[4] = {(val >> 2) & 1, (val >> 1) & 1, val & 1, dir};
                        for (int b = 0; b < 4; b++) {
                            double& t = bits[b] ? l1[b] : l0[b];
                            t = t < -1e299 ? met : lse(t, met);
                        }
                    }
                for (int b = 0; b < 4; b++) stream[12 * sp + 4 * g + b] = (float)std::clamp(l0[b] - l1[b], -50.0, 50.0);
            }
        }
        return mean / sig2 > 4.0;
    }

    // Weak / Normal / Fast: channel from the pilots (time per carrier, then frequency), noise from the off cells.
    bool demodOfdm(const std::vector<std::pair<int, int>>& cells, std::vector<float>& stream, float& snrOut) {
        const auto& F = dftTable();
        const int dEnd = cells.back().first + 1;
        const int D0 = std::max(0, dStart - 8);
        int D1 = dEnd + 8;
        while (D1 > dEnd && slotStart(bodyOf(D1 - 1)) + kSlot + 1 > (double)x.size()) D1--;
        const int N = D1 - D0;
        std::vector<std::array<cf, kCarriers>> Y(N);
        std::vector<double> wN(N), tSlot(N);
        for (int i = 0; i < N; i++) {
            const int b = bodyOf(D0 + i);
            const long n0 = std::lround(slotStart(b)) + kCp - kWinLead;
            std::array<cf, kUseful> sm;
            double w = 0;
            for (int m = 0; m < kUseful; m++) {
                const float g = buzzGain(s, (double)(kVLen + b * kSlot + kCp - kWinLead + m) / kFs);
                const long p = n0 + m;
                sm[m] = (p >= 0 && p < (long)x.size()) ? derot(p) / g : cf(0, 0);
                w += 1.0 / (g * g);
            }
            wN[i] = w / kUseful;
            tSlot[i] = (double)b * kSlot / kFs;
            for (int k = 0; k < kCarriers; k++) {
                cf acc(0, 0);
                for (int m = 0; m < kUseful; m++) acc += sm[m] * F[k][m];
                Y[i][k] = acc / (float)kUseful;
            }
        }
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
        const double fres = fw > 0 ? fs / fw : 0.0;
        auto rot = [&](int i, double sgn) {
            const double ph = sgn * 2 * kPi * fres * tSlot[i];
            return cf((float)std::cos(ph), (float)std::sin(ph));
        };
        // per even carrier: pilots in time order, interpolated in time (residual offset taken out and put back)
        std::vector<std::array<cf, kCarriers>> Hc(N);
        for (int k = 0; k < kCarriers; k += 2) {
            std::vector<int> pi;
            for (int i = 0; i < N; i++) if (isPilot(s, k, D0 + i)) pi.push_back(i);
            for (int i = 0; i < N; i++) {
                cf h(0, 0);
                if (!pi.empty()) {
                    auto it = std::lower_bound(pi.begin(), pi.end(), i);
                    if (it == pi.end()) h = pil(pi.back(), k) * rot(pi.back(), -1);
                    else if (*it == i || it == pi.begin()) h = pil(*it, k) * rot(*it, -1);
                    else {
                        const int a = *(it - 1), b = *it;
                        const double u = (tSlot[i] - tSlot[a]) / (tSlot[b] - tSlot[a]);
                        h = (float)(1 - u) * pil(a, k) * rot(a, -1) + (float)u * pil(b, k) * rot(b, -1);
                    }
                }
                Hc[i][k] = h * rot(i, +1);
            }
        }
        // frequency: odd carriers between their even neighbours, with the phase slope across the band taken out
        for (int i = 0; i < N; i++) {
            cf zs(0, 0);
            for (int k = 0; k + 2 < kCarriers; k += 2) zs += Hc[i][k + 2] * std::conj(Hc[i][k]);
            const double slope = std::arg(zs) / 2;   // per carrier
            std::array<cf, kCarriers> h;
            for (int k = 0; k < kCarriers; k += 2) h[k] = Hc[i][k] * std::polar(1.f, (float)(-slope * k));
            for (int k = 1; k < kCarriers; k += 2)
                h[k] = k + 1 < kCarriers ? 0.5f * (h[k - 1] + h[k + 1]) : 1.5f * h[k - 1] - 0.5f * h[k - 3];
            for (int k = 1; k < kCarriers; k += 2) Hc[i][k] = h[k] * std::polar(1.f, (float)(slope * k));
        }
        // noise from the off cells, pilot power for the presence check
        double en = 0, ep = 0, eh = 0;
        int nn = 0, np = 0;
        for (int i = 0; i < N; i++)
            for (int k = 0; k < kCarriers; k++) {
                if (isPilot(s, k, D0 + i)) { ep += std::norm(Y[i][k]) / wN[i]; eh += std::norm(Hc[i][k]); np++; }
                else if (!cellOn(s, k, D0 + i)) { en += std::norm(Y[i][k]) / wN[i]; nn++; }
            }
        const double N0 = nn ? std::max(1e-20, en / nn) : 1e-20;
        snrOut = (float)(10 * std::log10(std::max(1e-3, (np ? eh / np : 0) / N0)));
        const int bps = params(s).bitsPerCell;
        for (size_t c = 0; c < cells.size(); c++) {
            const int i = cells[c].first - D0, k = cells[c].second;
            const cf h = Hc[i][k];
            const float hh = std::max(1e-20f, std::norm(h));
            kaalm::qamDemap(Y[i][k] / h, (float)(N0 * wN[i] * 1.15) / hh, bps, &stream[c * bps]);
        }
        return np && ep / np > 1.5 * N0;
    }
};

KaalHfReceiver::KaalHfReceiver() : p_(std::make_unique<Impl>()) {}
KaalHfReceiver::~KaalHfReceiver() = default;

void KaalHfReceiver::push(const cf* air, size_t n) {
    p_->air.insert(p_->air.end(), air, air + n);
    p_->decimate(false);
    p_->run();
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
