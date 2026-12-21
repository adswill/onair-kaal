// Copyright (c) 2026 Kristijonas Adomaitis (adswill). All rights reserved.
// Use is governed by the KAVL Source Licence (LICENSE).

// KAVL receiver (kavl/include/kavl/kavl_rx.h).
#include "kavl/kavl_rx.h"
#include "kavl/kavl_ldpc.h"
#include "kavl/kavl_resampler.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <thread>

namespace kavl {

namespace {

constexpr double kPi = 3.141592653589793;
constexpr double kTwoPi = 6.283185307179586;

// Raised-cosine pulse (the transmit and matched filters together) at x samples, 4 samples per symbol.
double rcPulse(double x) {
    const double t = x / kSps;
    const double s = std::fabs(t) < 1e-9 ? 1.0 : std::sin(kPi * t) / (kPi * t);
    const double d = 1.0 - (2.0 * kRrcBeta * t) * (2.0 * kRrcBeta * t);
    if (std::fabs(d) < 1e-6) return s * (kPi / 4.0);
    return s * std::cos(kPi * kRrcBeta * t) / d;
}

// Gain of the early-late timing detector: y(T+1) - y(T-1) = -2 eps rc'(1) for a timing error eps (samples).
double timingGain() {
    const double h = 1e-3;
    return -2.0 * (rcPulse(1.0 + h) - rcPulse(1.0 - h)) / (2.0 * h);
}

void lsLine(const std::vector<double>& x, const std::vector<double>& y, double& a, double& b) {
    const size_t n = x.size();
    double sx = 0, sy = 0, sxx = 0, sxy = 0;
    for (size_t i = 0; i < n; i++) {
        sx += x[i];
        sy += y[i];
        sxx += x[i] * x[i];
        sxy += x[i] * y[i];
    }
    const double den = n * sxx - sx * sx;
    b = std::fabs(den) > 1e-12 ? (n * sxy - sx * sy) / den : 0.0;
    a = n ? (sy - b * sx) / n : 0.0;
}

}  // namespace

struct Receiver::Impl {
    Options o;
    const Layout& lay;            // the frame layout of the profile (o.layout)
    double detThr, cohMin, nextMin;   // thresholds: a shorter preamble has more noise peaks, so they are higher
    std::unique_ptr<Resampler> rs;
    std::vector<cf> rsOut;
    cf dc{0, 0}, w{0, 0};
    bool dcInit = false;
    std::vector<cf> buf, mf, q;   // input at 4 sps, matched filter output, q[k] = mf[k + 4] conj(mf[k])
    long mfDone = 0;              // mf[i] valid for i < mfDone
    long scan = 0;
    long long base = 0;           // absolute 4-sps index of buf[0]
    int rejects = 0;
    double bPrev = 0.0;           // clock drift of the last frame (samples per symbol)
    bool haveB = false;
    std::vector<cf> dref;         // conj of the preamble's symbol-to-symbol products
    std::unique_ptr<CorrPlan> dplan;   // the spectrum of dtaps, made once
    std::vector<cf> dtaps;        // dref at every kSps-th tap: the differential correlation as one FFT correlation over q
    std::vector<cf> dcor;         // dcor[n] = sum_m q[n + kSps m] dref[m], valid for n < dDone
    long dDone = 0;
    std::vector<double> pe;       // pe[i] = |mf[i]|^2 + pe[i - kSps]: the preamble window's energy in O(1)
    double kt = timingGain();

    explicit Impl(const Options& op) : o(op), lay(layout(op.layout)) {
        const double shortK = std::sqrt(831.0 / (lay.preamble - 1));   // the noise floor of the metric grows by this against the long preamble
        detThr = o.detect * shortK;
        cohMin = lay.preamble < 400 ? 0.45 : 0.25;
        nextMin = lay.preamble < 400 ? 0.5 : 0.3;
        const double r4 = kSps * o.symRate;
        if (o.inRate > 0 && std::fabs(o.inRate - r4) > 1e-6 * r4) {
            rs = std::make_unique<Resampler>();
            if (!rs->configure(o.inRate, r4)) rs.reset();
        }
        const auto& p = preambleSymbols(o.layout);
        dref.resize(lay.preamble - 1);
        for (int m = 0; m < lay.preamble - 1; m++) dref[static_cast<size_t>(m)] = std::conj(p[static_cast<size_t>(m + 1)] * std::conj(p[static_cast<size_t>(m)]));
        dtaps.assign(static_cast<size_t>(kSps * (lay.preamble - 2) + 1), cf(0, 0));
        for (int m = 0; m < lay.preamble - 1; m++) dtaps[static_cast<size_t>(kSps * m)] = dref[static_cast<size_t>(m)];
        dplan = std::make_unique<CorrPlan>(dtaps);
    }

    void reset() {
        if (rs) rs->reset();
        dc = w = cf(0, 0);
        dcInit = false;
        buf.clear();
        mf.clear();
        q.clear();
        dcor.clear();
        pe.clear();
        dDone = 0;
        mfDone = scan = 0;
        base = 0;
        rejects = 0;
        bPrev = 0.0;
        haveB = false;
    }

    // DC removal and blind IQ-imbalance correction of a chunk, in place.
    void iqFix(cf* x, size_t n) {
        if (!o.iqCorrect || n == 0) return;
        cf mean(0, 0);
        for (size_t i = 0; i < n; i++) mean += x[i];
        mean /= static_cast<float>(n);
        const float a = dcInit ? std::min(1.f, static_cast<float>(n) / 200000.f) : 1.f;
        dc = dc * (1.f - a) + mean * a;
        dcInit = true;
        double pr = 0, pi = 0, pw = 0;
        const float dr = dc.real(), di = dc.imag(), wr = w.real(), wi = w.imag();
        float* p = reinterpret_cast<float*>(x);
        for (size_t i0 = 0; i0 < n; i0 += 512) {   // sums in float over 512 samples, then into the double totals
            const size_t i1 = std::min(n, i0 + 512);
            float sr = 0.f, si = 0.f, sw = 0.f;
            for (size_t i = i0; i < i1; i++) {
                const float yr = p[2 * i] - dr, yi = p[2 * i + 1] - di;
                const float cr = wr * yr + wi * yi, ci = wi * yr - wr * yi;   // w * conj(y)
                const float zr = yr - cr, zi = yi - ci;
                p[2 * i] = zr;
                p[2 * i + 1] = zi;
                sr += zr * zr - zi * zi;
                si += 2.f * zr * zi;
                sw += zr * zr + zi * zi;
            }
            pr += sr; pi += si; pw += sw;
        }
        if (pw > 1e-20) {
            const float g = std::min(1.f, static_cast<float>(n) / 100000.f);
            w += cf(static_cast<float>(pr / pw), static_cast<float>(pi / pw)) * (0.5f * g);
        }
    }

    // The frame search runs on a short, cheap filter (roll-off 0.25, 12 symbols): the differential preamble metric does not need the exact matched filter,
    // which buildLocal applies per frame.
    static const std::vector<float>& detectTaps() {
        static const std::vector<float> t = rrcTaps(0.25f, kSps, 12);
        return t;
    }
    void computeMf() {
        const auto& taps = detectTaps();
        const long nt = static_cast<long>(taps.size()), half = nt / 2;
        const long avail = static_cast<long>(buf.size()) - (nt - 1 - half);
        if (avail <= mfDone) return;
        mf.resize(static_cast<size_t>(avail));
        // taps outermost, samples innermost (contiguous floats: vectorises); the samples before the buffer start (j < 0) count as zero
        const long cnt = avail - mfDone;
        float* acc = reinterpret_cast<float*>(mf.data()) + 2 * mfDone;
        std::fill(acc, acc + 2 * cnt, 0.f);
        const float* in = reinterpret_cast<const float*>(buf.data());
        for (long c0 = 0; c0 < cnt; c0 += 1024) {   // in tiles that stay in the cache across the taps
            const long c1 = std::min(cnt, c0 + 1024);
            for (long k = 0; k < nt; k++) {
                const float t = taps[static_cast<size_t>(k)];
                const long i0 = std::max<long>(c0, std::max<long>(0, half - k - mfDone));   // first i - mfDone with j = i - half + k >= 0
                const float* src = in + 2 * (mfDone - half + k);
                for (long i = 2 * i0; i < 2 * c1; i++) acc[i] += t * src[i];
            }
        }
        const long q0 = static_cast<long>(q.size());
        if (avail - kSps > q0) {
            q.resize(static_cast<size_t>(avail - kSps));
            for (long i = q0; i < avail - kSps; i++) q[static_cast<size_t>(i)] = mf[static_cast<size_t>(i + kSps)] * std::conj(mf[static_cast<size_t>(i)]);
        }
        mfDone = avail;
    }

    // Differential preamble metric at sample n < dDone: |sum of the 831 symbol-to-symbol products against the preamble's| / the window's energy.
    // About 1 on a clean preamble, 0.17 at -6 dB, 0.035 on noise or data (so 0.12 finds frames to about -6 dB with few false starts).
    double metric(long n, cf* dOut = nullptr) const {
        const cf d = dcor[static_cast<size_t>(n)];
        const long hi = n + kSps * (lay.preamble - 1);
        const double e = pe[static_cast<size_t>(hi)] - (n >= kSps ? pe[static_cast<size_t>(n - kSps)] : 0.0);
        if (dOut) *dOut = d;
        return e > 1e-20 ? std::abs(d) / e : 0.0;
    }
    // the correlation and the energy sums for everything computeMf added (one FFT correlation per push instead of 831 products per sample)
    void computeDetect() {
        for (long i = static_cast<long>(pe.size()); i < mfDone; i++)
            pe.push_back(std::norm(mf[static_cast<size_t>(i)]) + (i >= kSps ? pe[static_cast<size_t>(i - kSps)] : 0.0));
    }
    // The correlation is made on demand, one FFT block at a time, from the scan position on: the body of a frame that has been decoded is never searched
    // for a preamble, so its correlation is skipped (dcor[n] is only read for n >= scan - 1). False while nothing more can be made.
    bool extendDetect() {
        const long nt = static_cast<long>(dtaps.size());
        const long upto = static_cast<long>(q.size()) - (nt - 1);
        if (upto <= dDone) return false;
        const long from = std::max(dDone, scan - 4), to = std::min(upto, from + (dplan->n - (dplan->nt - 1)));
        if (to <= from) return false;
        if (dcor.size() < static_cast<size_t>(to)) dcor.resize(static_cast<size_t>(to));
        dplan->run(q.data() + from, to - from, dcor.data() + from);
        dDone = to;
        return true;
    }

    // The matched filter output of one frame with the carrier offset removed BEFORE the filter (at roll-off 0.02 the filter's edge is only about 4 kHz
    // wide: filtering first would cut an offset signal's edge and let noise in at the other side). loc[i - locBase] for buffer indices from .. to.
    std::vector<cf> loc, mixed;
    long locBase = 0;
    void buildLocal(long from, long to, double fSym) {
        const auto& taps = rrc();
        const long nt = static_cast<long>(taps.size()), half = nt / 2, len = to - from;
        mixed.assign(static_cast<size_t>(len + nt), cf(0, 0));
        // the offset removed by a running phasor, made exact again every 1024 samples
        const double w = -kTwoPi * fSym / kSps;
        const cf step(static_cast<float>(std::cos(w)), static_cast<float>(std::sin(w)));
        cf ph(0, 0);
        for (long i = 0; i < len + nt; i++) {
            const long j = from - half + i;
            if ((i & 1023) == 0) {
                const double a = w * static_cast<double>(j);
                ph = cf(static_cast<float>(std::cos(a)), static_cast<float>(std::sin(a)));
            }
            if (j >= 0 && j < static_cast<long>(buf.size())) mixed[static_cast<size_t>(i)] = buf[static_cast<size_t>(j)] * ph;
            ph *= step;
        }
        loc.assign(static_cast<size_t>(len), cf(0, 0));
        firFft(mixed.data(), len, taps, loc.data());   // the taps are symmetric, so this is the matched filter
        locBase = from;
    }

    // Cubic (4-point Lagrange) interpolation of the frame's matched filter output (buildLocal) at fractional buffer index t.
    cf at(double t) const {
        const long i = static_cast<long>(std::floor(t));
        const float m = static_cast<float>(t - static_cast<double>(i));
        auto v = [&](long k) {
            const long j = k - locBase;
            return (j >= 0 && j < static_cast<long>(loc.size())) ? loc[static_cast<size_t>(j)] : cf(0, 0);
        };
        return v(i - 1) * (-m * (m - 1) * (m - 2) / 6.0f) + v(i) * ((m + 1) * (m - 1) * (m - 2) / 2.0f) + v(i + 1) * (-(m + 1) * m * (m - 2) / 2.0f) +
               v(i + 2) * ((m + 1) * m * (m - 1) / 6.0f);
    }

    bool decodeFrame(double t0, double f0, RxFrame& rf, double& endT);
    std::vector<RxFrame> push(const cf* iq, size_t n);
};

bool Receiver::Impl::decodeFrame(double t0, double f0, RxFrame& rf, double& endT) {
    const auto& pre = preambleSymbols(o.layout);
    double a = 0.0, b = 0.0;   // timing: T(k) = t0 + a + (kSps + b) k
    auto T = [&](int k) { return t0 + a + (kSps + b) * k; };
    auto rot = [](double f, int k) {
        const double ph = -kTwoPi * f * k;
        return cf(static_cast<float>(std::cos(ph)), static_cast<float>(std::sin(ph)));
    };
    // coherent preamble correlation at sample t (carrier offset f removed), normalised to 0..1
    auto preCorr = [&](double t, double f, cf* sum = nullptr) {
        cf c(0, 0);
        double e = 0;
        for (int m = 0; m < lay.preamble; m++) {
            const cf y = at(t + kSps * m) * rot(f, m);
            c += y * std::conj(pre[static_cast<size_t>(m)]);
            e += std::norm(y);
        }
        if (sum) *sum = c;
        return e > 1e-20 ? std::abs(c) / std::sqrt(e * lay.preamble) : 0.0;
    };
    auto parabola = [](double m0, double m1, double m2) {
        const double den = m0 - 2.0 * m1 + m2;
        return std::fabs(den) > 1e-12 ? std::clamp(0.5 * (m0 - m2) / den, -0.5, 0.5) : 0.0;
    };

    // 0. A cheap look at the preamble alone before the whole frame is filtered. The differential metric's offset (f0) is rough at low SNR (about
    //    0.03 cycles a symbol at -6 dB: tens of turns over 832 symbols). The 13 segments of 64 symbols are each correlated coherently; their
    //    energy, summed, tolerates an offset of a few thousandths, so a search over +-0.08 cycles a symbol in 0.004 steps (+-1 sample) finds the
    //    offset, and the phase from segment to segment refines it. A detection whose coherent correlation then stays low is noise: rejected for
    //    the price of one preamble, not the whole frame.
    {
        buildLocal(static_cast<long>(std::floor(t0)) - 24, static_cast<long>(std::ceil(t0)) + kSps * lay.preamble + 48, f0);
        const int S = lay.preamble / lay.preambleSeg;
        auto segs = [&](double t, double ff, cf* c) {
            const double w = -kTwoPi * ff;
            const cf step(static_cast<float>(std::cos(w)), static_cast<float>(std::sin(w)));
            cf ph(1, 0);
            for (int k = 0; k < S; k++) c[k] = cf(0, 0);
            for (int m = 0; m < lay.preamble; m++) {
                c[m / lay.preambleSeg] += at(t + kSps * m) * ph * std::conj(pre[static_cast<size_t>(m)]);
                ph *= step;
            }
        };
        cf c[16];
        double bestE = -1.0, bestF = 0.0, bestT = t0;
        for (int ti = -1; ti <= 1; ti++)
            for (int fi = -20; fi <= 20; fi++) {
                segs(t0 + ti, fi * 0.004, c);
                double e = 0;
                for (int k = 0; k < S; k++) e += std::norm(c[k]);
                if (e > bestE) bestE = e, bestF = fi * 0.004, bestT = t0 + ti;
            }
        segs(bestT, bestF, c);
        cf acc(0, 0);
        for (int k = 0; k + 1 < S; k++) acc += c[k + 1] * std::conj(c[k]);
        bestF += std::arg(acc) / (kTwoPi * lay.preambleSeg);
        const double bestC = preCorr(bestT, bestF);
        // a real preamble gives about 0.45 at -6 dB and 0.7 at 0 dB; noise about 0.035, at most about 0.15 over the search
        if (bestC < cohMin) return false;
        f0 += bestF;
        t0 = bestT;
    }
    // the frame (and the next frame's preamble) through the matched filter with the offset removed; f below is the residual offset
    buildLocal(static_cast<long>(std::floor(t0)) - 16, static_cast<long>(std::ceil(t0)) + kSps * (lay.frameSyms + lay.preamble) + 120, f0);

    // 1. fine carrier offset from the preamble quarters, then the start time from the coherent correlation (parabola over +-1 sample), twice
    double f = 0.0;
    cf h(0, 0);
    double nvPre = 1.0;
    for (int pass = 0; pass < 2; pass++) {
        const int S = lay.preamble / lay.preambleSeg;
        cf Q[16] = {};
        for (int m = 0; m < lay.preamble; m++) Q[m / lay.preambleSeg] += at(T(m)) * rot(f, m) * std::conj(pre[static_cast<size_t>(m)]);
        cf acc(0, 0);
        for (int i = 0; i + 1 < S; i++) acc += Q[i + 1] * std::conj(Q[i]);
        f += std::arg(acc) / (kTwoPi * lay.preambleSeg);
        const double c0 = preCorr(t0 - 1.0, f), c1 = preCorr(t0, f), c2 = preCorr(t0 + 1.0, f);
        t0 += parabola(c0, c1, c2);
    }
    preCorr(t0, f, &h);
    h /= static_cast<float>(lay.preamble);
    {
        double nv = 0;
        for (int m = 0; m < lay.preamble; m++) nv += std::norm(at(T(m)) * rot(f, m) * std::conj(pre[static_cast<size_t>(m)]) - h);
        nvPre = std::max(1e-4, nv / lay.preamble / std::max(1e-20, static_cast<double>(std::norm(h))));
    }
    if (std::norm(h) < 1e-20) return false;

    // 2. header (BPSK turned by a quarter turn per symbol). At 0 dB the preamble's offset is only good to about 0.0015 cycles a symbol: up to a
    //    quarter turn by the header's end, which failed a quarter of the headers there. So when the CRC fails, the header is tried again at small
    //    offsets around it (8 more, up to +-0.0032); the CRC, the version and a known modcod pick the right one.
    static const cf quarter[4] = {cf(1, 0), cf(0, -1), cf(-1, 0), cf(0, 1)};   // conj(j^i)
    std::vector<float> hl(kHeaderCodedBits);
    std::vector<cf> hy(lay.headerSyms);
    for (int i = 0; i < lay.headerSyms; i++) {
        const int k = lay.headerStart + i;
        hy[static_cast<size_t>(i)] = at(T(k)) * rot(f, k) * quarter[i % 4] / h;
    }
    bool hdrOk = false;
    for (int tryI = 0; tryI < 9 && !hdrOk; tryI++) {
        const double df = (tryI == 0 ? 0 : (tryI + 1) / 2 * (tryI % 2 ? 1 : -1)) * 0.0002;
        const int mid = lay.preamble / 2;   // h is the phase at the preamble's middle
        for (int i = 0; i < kHeaderCodedBits; i++) {
            float sum = 0.f;   // the lay.headerRepeat copies of coded bit i, combined
            for (int r = 0; r < lay.headerRepeat; r++) {
                const int j = r * kHeaderCodedBits + i;
                sum += (hy[static_cast<size_t>(j)] * rot(df, lay.headerStart + j - mid)).real();
            }
            hl[static_cast<size_t>(i)] = static_cast<float>(4.0 * sum / nvPre);
        }
        const auto hb = viterbiDecode(hl);
        if (hb.size() >= static_cast<size_t>(kHeaderInfoBits) && parseHeader(hb.data(), rf.hdr) && modcod(rf.hdr.modcod)) {
            hdrOk = true;
            f += df;
        }
    }
    if (!hdrOk) return false;
    const Modcod* mc = modcod(rf.hdr.modcod);
    if (!mc || layoutOfModcod(mc->id) != o.layout) return false;   // another layout than the profile's: not this receiver's signal
    rf.mc = mc;
    if (o.headerOnly) {
        rf.cfoHz = (f0 + f) * o.symRate;
        endT = T(lay.frameSyms);
        return true;
    }

    // 3. clock drift from the next frame's preamble (exact: no data around it), else the last frame's
    bool haveDrift = false;
    {
        const double pred = t0 + (kSps + (haveB ? bPrev : 0.0)) * lay.frameSyms;
        double best = 0.0, bt = 0.0;
        for (int d = -48; d <= 48; d++) {
            const double c = preCorr(pred + d, f);
            if (c > best) {
                best = c;
                bt = pred + d;
            }
        }
        if (best > nextMin) {   // the next preamble is there (about 0.45 even at -6 dB)
            bt += parabola(preCorr(bt - 1.0, f), best, preCorr(bt + 1.0, f));
            b = (bt - t0) / lay.frameSyms - kSps;
            haveDrift = true;
            bPrev = b;
            haveB = true;
        } else if (haveB) {
            b = bPrev;
            haveDrift = true;
        }
    }

    // 4. pilots: timing fine-tuning, carrier phase, gains
    const RegionMap& rm = regionMap(o.layout);
    std::vector<int> pk(lay.pilots);
    std::vector<double> pkd(lay.pilots);
    for (int i = 0; i < lay.pilots; i++) {
        pk[static_cast<size_t>(i)] = lay.regionStart + rm.pilot[static_cast<size_t>(i)];
        pkd[static_cast<size_t>(i)] = pk[static_cast<size_t>(i)];
    }
    auto smooth = [](const std::vector<cf>& g, int W) {
        std::vector<cf> s(g.size());
        const int n = static_cast<int>(g.size());
        for (int i = 0; i < n; i++) {
            cf acc(0, 0);
            int c = 0;
            for (int j = std::max(0, i - W); j <= std::min(n - 1, i + W); j++, c++) acc += g[static_cast<size_t>(j)];
            s[static_cast<size_t>(i)] = acc / static_cast<float>(c);
        }
        return s;
    };
    std::vector<cf> g(lay.pilots);
    auto pilotGains = [&]() {
        for (int i = 0; i < lay.pilots; i++) g[static_cast<size_t>(i)] = at(T(pk[static_cast<size_t>(i)])) * rot(f, pk[static_cast<size_t>(i)]) * std::conj(pilotSymbol(i));
    };
    // Early-late error per pilot, fitted with a line. The data next to each pilot disturbs the detector a lot at roll-off 0.02, so the line needs many pilots:
    // with a known drift one fit over all of them; without one (a lone first frame) the fit grows from the first pilots outwards.
    auto fitTiming = [&](int nP, bool slope) {
        pilotGains();
        const auto gs = smooth(g, std::max(1, 3 * 32 / lay.pilotGroup));
        std::vector<double> e(static_cast<size_t>(nP)), x(pkd.begin(), pkd.begin() + nP);
        for (int i = 0; i < nP; i++) {
            const int k = pk[static_cast<size_t>(i)];
            const cf dlt = (at(T(k) + 1.0) - at(T(k) - 1.0)) * rot(f, k) * std::conj(pilotSymbol(i));
            const double den = std::max(1e-20, static_cast<double>(std::norm(gs[static_cast<size_t>(i)]))) * kt;
            e[static_cast<size_t>(i)] = std::clamp((dlt * std::conj(gs[static_cast<size_t>(i)])).real() / den, -1.0, 1.0);
        }
        double ea, eb;
        lsLine(x, e, ea, eb);
        if (!slope) {
            double m = 0;
            for (double v : e) m += v;
            ea = m / nP;
            eb = 0;
        }
        a += ea;
        b += eb;
    };
    if (haveDrift) {
        fitTiming(lay.pilots, false);
        fitTiming(lay.pilots, false);
    } else {
        for (const int nP : {160 * 32 / lay.pilotGroup, 480 * 32 / lay.pilotGroup, lay.pilots}) {
            fitTiming(nP, true);
            fitTiming(nP, true);
        }
    }
    // carrier phase line over the pilots (residual offset)
    pilotGains();
    {
        std::vector<double> ph(lay.pilots);
        double prev = std::arg(g[0]);
        ph[0] = prev;
        for (int i = 1; i < lay.pilots; i++) {
            double p = std::arg(g[static_cast<size_t>(i)]);
            while (p - prev > kPi) p -= kTwoPi;
            while (p - prev < -kPi) p += kTwoPi;
            ph[static_cast<size_t>(i)] = p;
            prev = p;
        }
        double pa, pb;
        lsLine(pkd, ph, pa, pb);
        f += pb / kTwoPi;
    }
    pilotGains();
    // Weak signals: a code word that fails with the pilots averaged over +-8 is tried again with +-16 (+-24 under 0 dB, by the preamble's estimate).
    // The wide window gives a quieter reference at the very edge (QPSK 3/15 at -3.5 dB: 110 of 120 code words against 85) but follows the phase
    // more slowly, so it alone loses a few a little higher up; the retry keeps both.
    const double snrPre = 1.0 / nvPre;   // Es/N0 from the preamble (linear)
    const int pg = lay.pilotGroup;   // the windows are in pilots: a wider pilot spacing makes them proportionally narrower
    const int Wnarrow = std::max(1, o.pilotSmooth * 32 / pg);
    // The short layout (modcod 16 and up, 64-symbol pilot spacing, 16 and 64 points) averages the pilot gains over many more pilots: the estimate's noise costs
    // a 64-point code word about 0.5 dB with +-4 pilots (NUC-64 11/15: 14.5 dB gave 129 of 180 code words, +-32 gives 166). The narrow window is the retry
    // for a link with phase noise, which a wide window cannot follow.
    const int W = o.layout ? std::max(Wnarrow, o.pilotSmoothShort * 32 / pg) : Wnarrow;
    const int Wwide = snrPre < 1.0 ? std::max(W, 24 * 32 / pg) : std::max(W, 16 * 32 / pg);   // for a retry of failed code words (below)
    const auto gs = smooth(g, W);
    // the noise from the narrow window: a wide one cannot follow the remaining phase drift, and its residuals read as noise (2 dB too much at
    // -3 dB, which scaled every LLR too small)
    const int Wn = Wnarrow;
    const auto gn = Wn == W ? gs : smooth(g, Wn);
    double nvAbs = 0, sig = 0;
    for (int i = 0; i < lay.pilots; i++) {
        nvAbs += std::norm(g[static_cast<size_t>(i)] - gn[static_cast<size_t>(i)]);
        sig += std::norm(gs[static_cast<size_t>(i)]);
    }
    nvAbs = nvAbs / lay.pilots * (2.0 * Wn + 1.0) / (2.0 * Wn);
    sig /= lay.pilots;
    double n0 = std::max(1e-5, nvAbs / std::max(1e-20, sig));
    rf.esn0Db = 10.0 * std::log10(1.0 / n0);

    // raw (carrier-corrected, not equalised) data symbols and the pilot-interpolated gain
    std::vector<cf> yRaw(lay.regionSyms), gain(lay.regionSyms);
    for (int r = 0; r < lay.regionSyms; r++) {
        const int k = lay.regionStart + r;
        yRaw[static_cast<size_t>(r)] = at(T(k)) * rot(f, k);
    }
    auto setGain = [&](const std::vector<cf>& gx) {
        for (int i = 0; i + 1 < lay.pilots; i++) {
            const int r0 = rm.pilot[static_cast<size_t>(i)], r1 = rm.pilot[static_cast<size_t>(i + 1)];
            for (int r = r0; r <= r1; r++) {
                const float u = static_cast<float>(r - r0) / static_cast<float>(r1 - r0);
                gain[static_cast<size_t>(r)] = gx[static_cast<size_t>(i)] * (1.f - u) + gx[static_cast<size_t>(i + 1)] * u;
            }
        }
    };
    setGain(gs);

    // 4. demap + decode
    const int nBits = mc->blocks * kLdpcN;
    const Ldpc& code = ldpcCode(mc->rate15);
    rf.blocks.assign(static_cast<size_t>(mc->blocks), RxBlock());
    std::vector<std::vector<uint8_t>> hard(static_cast<size_t>(mc->blocks));
    std::vector<cf> zs(kDataSyms);
    std::vector<float> llrTx(static_cast<size_t>(nBits)), llr(static_cast<size_t>(nBits));
    auto equalise = [&]() {
        for (int i = 0; i < kDataSyms; i++) {
            const int r = rm.data[static_cast<size_t>(i)];
            const cf gg = gain[static_cast<size_t>(r)];
            const float ng = std::norm(gg);   // y / g as y * conj(g) / |g|^2 (the library's complex division is slow)
            zs[static_cast<size_t>(i)] = ng > 1e-20f ? yRaw[static_cast<size_t>(r)] * std::conj(gg) * (1.f / ng) : cf(0, 0);
        }
    };
    auto decodeBlocks = [&]() {
        demapSoft(*mc, zs.data(), zs.size(), static_cast<float>(n0), llrTx.data());
        deinterleaveDescrambleLlr(llrTx.data(), llr.data(), nBits);
        auto one = [&](int bI) {
            RxBlock& blk = rf.blocks[static_cast<size_t>(bI)];
            std::vector<float> l(llr.begin() + static_cast<long>(bI) * kLdpcN, llr.begin() + static_cast<long>(bI + 1) * kLdpcN);
            for (int i = mc->payloadBytes * 8 + 32; i < mc->kBits; i++) l[static_cast<size_t>(i)] = 50.f;   // known zero padding
            for (auto& v : l) v = std::clamp(v, -50.f, 50.f);
            std::vector<uint8_t> hd;
            int iters = -1;
            bool pass = false;
            pass = code.ok() && code.decode(l, o.maxIter, hd, &iters);
            hard[static_cast<size_t>(bI)] = hd;
            if (!pass || hd.size() < static_cast<size_t>(mc->kBits)) return;
            std::vector<uint8_t> bytes(static_cast<size_t>(mc->payloadBytes), 0);
            for (int i = 0; i < mc->payloadBytes * 8; i++) bytes[static_cast<size_t>(i / 8)] = static_cast<uint8_t>(bytes[static_cast<size_t>(i / 8)] | ((hd[static_cast<size_t>(i)] & 1) << (7 - i % 8)));
            uint32_t crc = 0;
            for (int i = 0; i < 32; i++) crc = (crc << 1) | (hd[static_cast<size_t>(mc->payloadBytes * 8 + i)] & 1u);
            if (crc != crc32(bytes.data(), bytes.size())) return;
            blk.ok = true;
            blk.iters = iters;
            blk.bytes = std::move(bytes);
        };
        std::vector<std::thread> th;
        for (int bI = 1; bI < mc->blocks; bI++)
            if (!rf.blocks[static_cast<size_t>(bI)].ok) th.emplace_back(one, bI);
        if (!rf.blocks[0].ok) one(0);
        for (auto& t : th) t.join();
        int okCount = 0;
        for (const auto& b : rf.blocks) okCount += b.ok ? 1 : 0;
        return okCount;
    };
    equalise();
    int okCount = decodeBlocks();
    const int Wretry = o.layout ? Wnarrow : Wwide;
    if (o.pilotAdapt && okCount < mc->blocks && (o.layout || snrPre < 2.0) && Wretry != W) {   // the retry with the other window (only the failed code words)
        const int before = okCount;
        const auto hardNarrow = hard;
        setGain(smooth(g, Wretry));
        equalise();
        okCount = decodeBlocks();
        if (okCount == before) {   // no help: the decision-directed passes below start from the narrow window and its decisions, as without it
            hard = hardNarrow;
            setGain(gs);
            equalise();
        }
    }

    // decisions of the whole frame (decoder output; exact for the code words that passed) -> data symbols
    auto decisions = [&]() {
        std::vector<uint8_t> coded(static_cast<size_t>(nBits), 0);
        for (int bI = 0; bI < mc->blocks; bI++) {
            const auto& hd = hard[static_cast<size_t>(bI)];
            if (hd.size() >= static_cast<size_t>(kLdpcN)) {
                std::copy(hd.begin(), hd.begin() + kLdpcN, coded.begin() + static_cast<long>(bI) * kLdpcN);
            } else {   // no decoder output: hard decisions of the LLRs
                for (int i = 0; i < kLdpcN; i++) coded[static_cast<size_t>(bI * kLdpcN + i)] = llr[static_cast<size_t>(bI * kLdpcN + i)] < 0 ? 1 : 0;
            }
        }
        std::vector<uint8_t> tx(coded.size());
        interleaveScramble(coded.data(), tx.data(), nBits);
        return mapBits(*mc, tx.data(), tx.size());
    };

    // 5. decision-directed passes
    const int L = std::max(1, o.ddWindow);
    for (int pass = 0; o.ddPass && pass < 2 && okCount < mc->blocks; pass++) {
        const auto dec = decisions();
        std::vector<cf> ref(lay.regionSyms);
        for (int i = 0; i < lay.pilots; i++) ref[static_cast<size_t>(rm.pilot[static_cast<size_t>(i)])] = pilotSymbol(i);
        for (int i = 0; i < kDataSyms; i++) ref[static_cast<size_t>(rm.data[static_cast<size_t>(i)])] = dec[static_cast<size_t>(i)];
        // least-squares gain over +-L symbols (running sums)
        std::vector<cf> num(lay.regionSyms + 1, cf(0, 0));
        std::vector<double> den(lay.regionSyms + 1, 0.0);
        for (int r = 0; r < lay.regionSyms; r++) {
            num[static_cast<size_t>(r + 1)] = num[static_cast<size_t>(r)] + yRaw[static_cast<size_t>(r)] * std::conj(ref[static_cast<size_t>(r)]);
            den[static_cast<size_t>(r + 1)] = den[static_cast<size_t>(r)] + std::norm(ref[static_cast<size_t>(r)]);
        }
        std::vector<cf> g2(lay.regionSyms);
        double err = 0, pw = 0;
        for (int r = 0; r < lay.regionSyms; r++) {
            const int lo = std::max(0, r - L), hi = std::min(lay.regionSyms, r + L + 1);
            const double dd = den[static_cast<size_t>(hi)] - den[static_cast<size_t>(lo)];
            g2[static_cast<size_t>(r)] = dd > 1e-20 ? (num[static_cast<size_t>(hi)] - num[static_cast<size_t>(lo)]) / static_cast<float>(dd) : gain[static_cast<size_t>(r)];
            err += std::norm(yRaw[static_cast<size_t>(r)] - g2[static_cast<size_t>(r)] * ref[static_cast<size_t>(r)]);
            pw += std::norm(g2[static_cast<size_t>(r)]);
        }
        const double n0new = std::max(1e-5, err / std::max(1e-20, pw));
        const auto savedGain = gain;
        const double savedN0 = n0;
        gain = g2;
        n0 = n0new;
        equalise();
        const int nowOk = decodeBlocks();
        rf.ddPasses = pass + 1;
        if (nowOk <= okCount) {   // no gain: keep the earlier estimate for the display and the noise figure
            gain = savedGain;
            n0 = savedN0;
            equalise();
            break;
        }
        okCount = nowOk;
    }

    // modulation error ratio on the final decisions
    {
        const auto dec = decisions();
        double e = 0, s = 0;
        for (int i = 0; i < kDataSyms; i++) {
            e += std::norm(zs[static_cast<size_t>(i)] - dec[static_cast<size_t>(i)]);
            s += std::norm(dec[static_cast<size_t>(i)]);
        }
        rf.merDb = e > 1e-20 ? 10.0 * std::log10(s / e) : 99.0;
    }
    rf.allOk = okCount == mc->blocks;
    rf.cfoHz = (f0 + f) * o.symRate;
    rf.clockPpm = -b / kSps * 1e6;
    rf.dataSyms.assign(zs.begin(), zs.begin() + std::min<long>(2000, static_cast<long>(zs.size())));
    endT = T(lay.frameSyms);
    return true;
}

std::vector<RxFrame> Receiver::Impl::push(const cf* iq, size_t n) {
    std::vector<RxFrame> out;
    const size_t old = buf.size();
    if (rs) {
        rsOut.clear();
        std::vector<cf> tmp(iq, iq + n);
        iqFix(tmp.data(), tmp.size());
        rs->process(tmp.data(), tmp.size(), rsOut);
        buf.insert(buf.end(), rsOut.begin(), rsOut.end());
    } else {
        buf.insert(buf.end(), iq, iq + n);
        iqFix(buf.data() + old, n);
    }
    computeMf();
    computeDetect();

    const double ratio = (o.inRate > 0 ? o.inRate : kSps * o.symRate) / (kSps * o.symRate);
    for (;;) {
        while (scan + 16 >= dDone && extendDetect()) {}
        if (scan + 16 >= dDone) break;
        const double m = metric(scan);
        if (m < detThr) {
            scan++;
            continue;
        }
        // peak within the next 12 samples
        while (scan + 13 >= dDone && extendDetect()) {}
        if (scan + 13 >= dDone) break;
        long best = scan;
        double bm = m;
        for (long k = scan + 1; k <= scan + 12; k++) {
            const double mk = metric(k);
            if (mk > bm) {
                bm = mk;
                best = k;
            }
        }
        // the whole frame must be in the buffer
        const long need = best + static_cast<long>(kSps * (lay.frameSyms + lay.preamble) * 1.0005) + 160;   // the next frame's preamble too
        if (need >= mfDone) break;
        cf dpk;
        metric(best, &dpk);
        double frac = 0.0;
        if (best > 0) {
            const double m0 = metric(best - 1), m2 = metric(best + 1), den = m0 - 2.0 * bm + m2;
            if (std::fabs(den) > 1e-12) frac = std::clamp(0.5 * (m0 - m2) / den, -0.5, 0.5);
        }
        const double t0 = static_cast<double>(best) + frac;
        const double f0 = std::arg(dpk) / kTwoPi;
        RxFrame rf;
        double endT = 0;
        const bool okF = decodeFrame(t0, f0, rf, endT);
        if (okF) {
            rf.startSample = (static_cast<double>(base) + t0) * ratio;
            out.push_back(std::move(rf));
            scan = std::max(scan + 1, static_cast<long>(std::floor(endT)) - 3 * kSps);
        } else {
            rejects++;
            scan = best + kSps;
        }
    }
    // drop what is behind the scan position
    if (scan > (1L << 21)) {
        const long drop = scan - 4096;
        buf.erase(buf.begin(), buf.begin() + drop);
        mf.erase(mf.begin(), mf.begin() + drop);
        q.erase(q.begin(), q.begin() + std::min<long>(drop, static_cast<long>(q.size())));
        dcor.erase(dcor.begin(), dcor.begin() + std::min<long>(drop, static_cast<long>(dcor.size())));
        pe.erase(pe.begin(), pe.begin() + std::min<long>(drop, static_cast<long>(pe.size())));
        dDone -= drop;
        mfDone -= drop;
        scan -= drop;
        base += drop;
    }
    return out;
}

Receiver::Receiver() : Receiver(Options()) {}
Receiver::Receiver(const Options& o) : d_(std::make_unique<Impl>(o)) {}
Receiver::~Receiver() = default;
std::vector<RxFrame> Receiver::push(const cf* iq, size_t n) { return d_->push(iq, n); }
void Receiver::reset() { d_->reset(); }
int Receiver::headerRejects() const { return d_->rejects; }
cf Receiver::iqWeight() const { return d_->w; }

}  // namespace kavl
