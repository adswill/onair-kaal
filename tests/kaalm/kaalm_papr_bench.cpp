// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KAAL-M peak (PAPR) bench: how much hotter a transmitter amplifier can run with lower signal peaks. Sender side only; nothing here
// changes what the engine sends. It rebuilds each superframe's cells from the generator, modulates them with a copy of OfdmModulator
// (checked equal to the generator's output) under several peak reduction methods, and measures:
//  - PAPR: 99.9 % point of the envelope (analytic signal) CCDF, and the MER the method leaves (outward moves of outer points do not count);
//  - a Rapp solid-state amplifier (p = 2, 3): the smallest back-off that keeps the shoulders >= 40 dBc (mean PSD 3..6 % of the width
//    outside each edge, worst side, against the mean in-band PSD) and the amplifier's own threshold loss <= 0.3 dB (amplifier MER >=
//    threshold SNR + 11.7 dB), and the mean output power there;
//  - the real receiver at today's threshold SNR (and 0.5 dB below), through the amplifier at that back-off: superframes decoded.
// Build: cmake --build <dir> --target kaalm_papr_bench; run: kaalm_papr_bench (KAALM_PAPR_QUICK=1: no receiver runs).
#include "dect2/kaalm/generator.h"
#include "dect2/kaalm/multilevel.h"
#include "dect2/kaalm/receiver.h"
#include "hf_channel.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

using namespace dect2::kaalm;
using cd = std::complex<double>;

static size_t pow2(size_t n) { size_t m = 1; while (m < n) m <<= 1; return m; }

struct Method {
    const char* name;
    bool clip = true;        // clip + filter
    float clipDb = 6.5f;
    int iters = 3;
    bool preAbs = false;     // preamble clipped to the data symbols' absolute level (today: 2 dB under its own RMS ratio)
    int aceIters = 0;        // active constellation extension iterations before the clip (0 = none)
    float aceDb = 4.f;       // ACE target peak above RMS
    float aceCap = 2.f;      // outer points move out to at most this times their axis value
    int wola = 0;            // overlapped symbol joins of this many samples (0 = today's taper)
    int wolaHead = 0;        // and this many into the symbol's own prefix
};

struct Sig {
    const BroadcastProfile* p;
    OfdmConfig oc;
    int frames = 0;
    std::vector<std::vector<std::vector<cf>>> X;   // nominal cells: frame, symbol (0 = preamble), carrier
};

static Sig buildSig(ProfileId id, int sf, std::vector<float>* genOut) {
    Generator g;
    g.setProfile(id);
    Sig s;
    s.p = &g.profile();
    s.p = &profileById(id);
    SlotInput in;
    in.channels = s.p->stereo ? 2 : 1;
    const size_t n = (size_t)(s.p->superframeSeconds() * sf * 48000);
    in.pcm.resize(n * in.channels);
    for (size_t i = 0; i < n; i++) for (int c = 0; c < in.channels; c++) in.pcm[i * in.channels + c] = (float)(0.2 * std::sin(2 * M_PI * 330 * i / 48000.0) + 0.05 * std::sin(2 * M_PI * 1234.5 * i / 48000.0));
    in.name = "S"; in.callsign = "ABC123";
    for (int sl = 0; sl < s.p->slots; sl++) g.setSlot(sl, in);
    *genOut = g.render();
    s.oc = ofdmConfigFor(*s.p);
    const OfdmLayout L(s.oc);
    s.frames = (int)(genOut->size() / L.frameSamples());
    const int K = s.oc.numCarriers, bps = s.oc.bitsPerCell;
    for (int f = 0; f < s.frames; f++) {
        std::vector<uint8_t> bits(L.bitsPerFrame(), 0);
        for (int sl = 0; sl < s.p->slots; sl++) MultilevelMapper(*s.p, sl).encode(g.slotLevelBytes(sl, f), bits);
        std::vector<std::vector<cf>> X(s.oc.nSymbols + 1, std::vector<cf>(K));
        for (int k = 0; k < K; k++) X[0][k] = L.preambleValue(k);
        for (int t = 0; t < s.oc.nSymbols; t++) for (int k = 0; k < K; k++) if (L.isPilot(t, k)) X[t + 1][k] = L.pilotValue(t, k);
        const auto& cells = L.cells();
        for (size_t j = 0; j < cells.size(); j++) X[cells[j].sym + 1][cells[j].car] = qamMap(&bits[j * bps], bps);
        s.X.push_back(std::move(X));
    }
    return s;
}

static float taperGain(float x) { const float s = std::sin(0.5f * 3.14159265f * x); return s * s; }

// A copy of OfdmModulator::modulateFrame (method "today" must equal it), with the alternative peak reduction steps.
static std::vector<float> modulate(const Sig& s, const Method& m) {
    const OfdmConfig& c = s.oc;
    const OfdmLayout L(c);
    const int N = c.fftSize, K = c.numCarriers, P = L.symbolLen(), fb = L.firstBin();
    const int mm = c.bitsPerCell / 2;
    const float amax = (float)((1 << mm) - 1) / std::sqrt(2.f * (float)((1 << mm) * (1 << mm) - 1) / 3.f) - 1e-4f;
    const float scale = c.outRms / std::sqrt(0.5f * (float)K);
    std::vector<float> out;
    std::vector<cf> body(N), dx(N), C(N);
    std::vector<float> carry((size_t)std::max(1, m.wolaHead));
    for (int f = 0; f < s.frames; f++) {
        const auto& X = s.X[f];
        double dataPow = 0;   // nominal sum |X|^2 of a data symbol (= body RMS^2)
        for (int t = 1; t <= c.nSymbols; t++) for (int k = 0; k < K; k++) dataPow += std::norm(X[t][k]);
        dataPow /= c.nSymbols;
        const size_t o0 = out.size();
        out.resize(o0 + (size_t)(c.nSymbols + 1) * P);
        for (int t = 0; t <= c.nSymbols; t++) {
            std::fill(body.begin(), body.end(), cf(0, 0));
            for (int k = 0; k < K; k++) body[fb + k] = X[t][k];
            fft(body, true);
            if (m.aceIters > 0 && t > 0) {   // active constellation extension: clip residual projected on the allowed (outward, outer point) moves
                std::vector<cf> Xc(X[t]);
                const float A = (float)std::sqrt(dataPow) * std::pow(10.f, m.aceDb / 20.f);
                for (int it = 0; it < m.aceIters; it++) {
                    for (int n = 0; n < N; n++) { const float a = std::abs(body[n]); C[n] = a > A ? body[n] * (A / a - 1.f) : cf(0, 0); }
                    fft(C, false);
                    std::fill(dx.begin(), dx.end(), cf(0, 0));
                    std::vector<cf> d(K);
                    for (int k = 0; k < K; k++) {
                        if (L.isPilot(t - 1, k)) continue;
                        const cf v = C[fb + k] / (float)N, x0 = X[t][k];
                        float re = 0, im = 0;
                        if (std::fabs(x0.real()) > amax && v.real() * x0.real() > 0) re = v.real();
                        if (std::fabs(x0.imag()) > amax && v.imag() * x0.imag() > 0) im = v.imag();
                        d[k] = cf(re, im);
                        dx[fb + k] = d[k];
                    }
                    fft(dx, true);
                    float best = 0, bestPk = 1e30f;   // step size: the one of a few that gives the lowest peak
                    for (float mu : {0.5f, 1.f, 2.f, 4.f}) {
                        float pk = 0;
                        for (int n = 0; n < N; n++) pk = std::max(pk, std::norm(body[n] + mu * dx[n]));
                        if (pk < bestPk) { bestPk = pk; best = mu; }
                    }
                    for (int k = 0; k < K; k++) {   // cap the extension
                        cf nx = Xc[k] + best * d[k];
                        const cf x0 = X[t][k];
                        if (std::fabs(nx.real()) > m.aceCap * std::fabs(x0.real())) nx.real(std::copysign(m.aceCap * std::fabs(x0.real()), x0.real()));
                        if (std::fabs(nx.imag()) > m.aceCap * std::fabs(x0.imag())) nx.imag(std::copysign(m.aceCap * std::fabs(x0.imag()), x0.imag()));
                        Xc[k] = nx;
                    }
                    std::fill(body.begin(), body.end(), cf(0, 0));
                    for (int k = 0; k < K; k++) body[fb + k] = Xc[k];
                    fft(body, true);
                }
            }
            if (m.clip && c.clipRatioDb > 0) {
                for (int it = 0; it < m.iters; it++) {
                    double e = 0;
                    for (const cf& v : body) e += std::norm(v);
                    float amp;
                    if (t == 0 && m.preAbs) amp = (float)std::sqrt(dataPow) * std::pow(10.f, m.clipDb / 20.f);
                    else {
                        const float ratioDb = t == 0 && c.preambleBoost > 1.f ? m.clipDb - 2.f : m.clipDb;
                        amp = (float)std::sqrt(e / N) * std::pow(10.f, ratioDb / 20.f);
                    }
                    for (cf& v : body) { const float a = std::abs(v); if (a > amp) v *= amp / a; }
                    fft(body, false);
                    for (int b = 0; b < N; b++)
                        if (b < fb || b >= fb + K || L.isEmpty(b - fb)) body[b] = cf(0, 0); else body[b] /= (float)N;
                    fft(body, true);
                }
            }
            float* o = &out[o0 + (size_t)t * P];
            for (int i = 0; i < c.cpLen; i++) o[i] = body[N - c.cpLen + i].real() * scale;
            for (int i = 0; i < N; i++) o[c.cpLen + i] = body[i].real() * scale;
            const int W = m.wola, Wh = m.wolaHead, Wx = W + Wh;   // as the generator: cross-fade over [-W, Wh) around each data symbol's start
            if (W > 0) {
                if (t == 0) for (int i = 0; i < c.taperHead; i++) o[i] *= taperGain((i + 0.5f) / (float)c.taperHead);
                else
                    for (int i = 0; i < Wx; i++) {
                        const int j = i - W;
                        const float g = taperGain((i + 0.5f) / (float)Wx);
                        if (j < 0) o[j] += body[N - c.cpLen + j].real() * scale * g; else o[j] = o[j] * g + carry[j];
                    }
                if (t < c.nSymbols)
                    for (int i = 0; i < Wx; i++) {
                        const int j = P - W + i;
                        const float g = taperGain((Wx - i - 0.5f) / (float)Wx);
                        if (j < P) o[j] *= g; else carry[j - P] = body[j - P].real() * scale * g;
                    }
                else for (int i = 0; i < W; i++) o[P - 1 - i] *= taperGain((i + 0.5f) / (float)W);
            } else {
                for (int i = 0; i < c.taperHead; i++) o[i] *= taperGain((i + 0.5f) / (float)c.taperHead);
                for (int i = 0; i < c.taperTail; i++) o[P - 1 - i] *= taperGain((i + 0.5f) / (float)c.taperTail);
            }
        }
    }
    return out;
}

// Complex baseband (centre of the band at 0 Hz), upsampled U times.
struct Bb { std::vector<cf> z; int U; size_t n; double fcBins; };
static Bb toBaseband(const Sig& s, const std::vector<float>& x, int U) {
    const OfdmLayout L(s.oc);
    const int N = s.oc.fftSize, K = s.oc.numCarriers;
    Bb b; b.U = U; b.n = x.size(); b.fcBins = L.firstBin() + K / 2;
    std::vector<cf> z = analyticSignal(x.data(), x.size());
    const size_t M = pow2(x.size());
    std::vector<cf> a(M, cf(0, 0));
    for (size_t i = 0; i < z.size(); i++) a[i] = z[i] * cf((float)std::cos(-2 * M_PI * b.fcBins * (double)(i % N) / N), (float)std::sin(-2 * M_PI * b.fcBins * (double)(i % N) / N));
    if (U == 1) { b.z = a; return b; }
    fft(a, false);
    std::vector<cf> u(M * U, cf(0, 0));
    for (size_t i = 0; i < M / 2; i++) { u[i] = a[i]; u[M * U - M / 2 + i] = a[M / 2 + i]; }
    fft(u, true);
    for (cf& v : u) v /= (float)M;
    b.z = std::move(u);
    return b;
}
// Back to real passband at fs (only the 0 .. fs/2 band of the original rate is kept).
static std::vector<float> toPassband(const Sig& s, const Bb& b) {
    const int N = s.oc.fftSize;
    const size_t M = b.z.size() / b.U;
    std::vector<cf> a(b.z);
    fft(a, false);
    std::vector<cf> d(M, cf(0, 0));
    const long lo = -(long)std::lround(b.fcBins * (double)M / N), hi = (long)M / 2 + lo;   // passband 0 .. fs/2 in baseband bins
    for (long f = lo; f < hi; f++) d[(size_t)((f % (long)M + (long)M) % (long)M)] = a[(size_t)((f % (long)a.size() + (long)a.size()) % (long)a.size())];
    fft(d, true);
    std::vector<float> x(b.n);
    for (size_t i = 0; i < b.n; i++) x[i] = (d[i] / (float)a.size() * cf((float)std::cos(2 * M_PI * b.fcBins * (double)(i % N) / N), (float)std::sin(2 * M_PI * b.fcBins * (double)(i % N) / N))).real();
    return x;
}

static double papr999(const std::vector<cf>& z, size_t n) {
    std::vector<float> p(n);
    double e = 0;
    for (size_t i = 0; i < n; i++) { p[i] = std::norm(z[i]); e += p[i]; }
    const size_t q = (size_t)(0.999 * n);
    std::nth_element(p.begin(), p.begin() + q, p.end());
    return 10 * std::log10(p[q] / (e / n));
}

// Cells of every data symbol from a baseband signal (phase of the window and the down shift removed); preamble skipped.
static std::vector<std::vector<std::vector<cf>>> demod(const Sig& s, const Bb& b) {
    const OfdmLayout L(s.oc);
    const int N = s.oc.fftSize, K = s.oc.numCarriers, P = L.symbolLen(), cp = s.oc.cpLen, U = b.U, NU = N * U;
    std::vector<std::vector<std::vector<cf>>> Y(s.frames, std::vector<std::vector<cf>>(s.oc.nSymbols + 1, std::vector<cf>(K)));
    std::vector<cf> a(NU);
    for (int f = 0; f < s.frames; f++)
        for (int t = 1; t <= s.oc.nSymbols; t++) {
            const long g = (long)f * L.frameSamples() + (long)t * P + cp / 4;
            for (int i = 0; i < NU; i++) a[i] = b.z[(size_t)(g * U + i)];
            fft(a, false);
            for (int k = 0; k < K; k++) {
                const double bin = L.firstBin() + k - b.fcBins;
                const double ph = -2 * M_PI * (L.firstBin() + k) * (double)(cp / 4 - cp) / N + 2 * M_PI * b.fcBins * (double)(g % N) / N;
                Y[f][t][k] = a[(size_t)(((long)bin % NU + NU) % NU)] * cf((float)std::cos(ph), (float)std::sin(ph));
            }
        }
    return Y;
}

// MER (dB) of Y against reference R over the data cells, complex gain fitted on the pilots. outwardFree: an outward move of an outer point is no error.
static double mer(const Sig& s, const std::vector<std::vector<std::vector<cf>>>& Y, const std::vector<std::vector<std::vector<cf>>>& R, bool outwardFree) {
    const OfdmLayout L(s.oc);
    const int K = s.oc.numCarriers, mm = s.oc.bitsPerCell / 2;
    const float amax = (float)((1 << mm) - 1) / std::sqrt(2.f * (float)((1 << mm) * (1 << mm) - 1) / 3.f) - 1e-4f;
    cd num = 0; double den = 0;
    for (int f = 0; f < s.frames; f++) for (int t = 1; t <= s.oc.nSymbols; t++) for (int k = 0; k < K; k++)
        if (L.isPilot(t - 1, k)) { num += cd(Y[f][t][k]) * std::conj(cd(R[f][t][k])); den += std::norm(R[f][t][k]); }
    const cd g = num / den;
    double es = 0, ee = 0;
    for (int f = 0; f < s.frames; f++) for (int t = 1; t <= s.oc.nSymbols; t++) for (int k = 0; k < K; k++) {
        if (L.isPilot(t - 1, k)) continue;
        const cd r = R[f][t][k];
        cd e = cd(Y[f][t][k]) / g - r;
        if (outwardFree) {
            const double re = std::fabs(r.real()) > amax && e.real() * r.real() > 0 ? 0 : e.real();
            const double im = std::fabs(r.imag()) > amax && e.imag() * r.imag() > 0 ? 0 : e.imag();
            e = cd(re, im);
        }
        es += std::norm(r); ee += std::norm(e);
    }
    return 10 * std::log10(es / std::max(ee, 1e-30));
}

static Bb rapp(const Bb& in, double iboDb, double pw, double* poutDb) {
    Bb b = in;
    double e = 0;
    for (size_t i = 0; i < in.n * in.U; i++) e += std::norm(in.z[i]);
    const double pin = e / (double)(in.n * in.U), asat = std::sqrt(pin * std::pow(10.0, iboDb / 10));
    double eo = 0;
    for (size_t i = 0; i < b.z.size(); i++) {
        const double r = std::abs(in.z[i]) / asat;
        b.z[i] = in.z[i] * (float)(1.0 / std::pow(1 + std::pow(r, 2 * pw), 1 / (2 * pw)));
        if (i < in.n * in.U) eo += std::norm(b.z[i]);
    }
    *poutDb = 10 * std::log10(eo / (double)(in.n * in.U) / (asat * asat));
    return b;
}

// Worst shoulder (dBc): mean PSD 3..6 % of the width (at least 4..8 carrier spacings) outside each edge against the mean in-band PSD.
static double shoulderDbc(const Sig& s, const Bb& b) {
    const int K = s.oc.numCarriers, NU = s.oc.fftSize * b.U, Lw = 2 * NU;   // bin = half a carrier spacing
    std::vector<double> psd(Lw, 0);
    std::vector<cf> a(Lw);
    int segs = 0;
    for (size_t st = 0; st + Lw <= b.n * b.U; st += Lw / 2, segs++) {
        for (int i = 0; i < Lw; i++) a[i] = b.z[st + i] * (float)(0.5 - 0.5 * std::cos(2 * M_PI * (i + 0.5) / Lw));
        fft(a, false);
        for (int i = 0; i < Lw; i++) psd[i] += std::norm(a[i]);
    }
    auto at = [&](double carriersFromCentre) { const long i = std::lround(carriersFromCentre * 2); return psd[(size_t)((i % Lw + Lw) % Lw)]; };
    double inb = 0; int ni = 0;
    for (double c = -K / 2.0 + 2; c <= K / 2.0 - 3; c += 0.5) { inb += at(c); ni++; }
    inb /= ni;
    const double a0 = std::max(4.0, 0.03 * K), a1 = std::max(8.0, 0.06 * K);
    double up = 0, lo = 0; int nb = 0;
    for (double c = a0; c <= a1; c += 0.5) { up += at(K / 2.0 - 0.5 + c); lo += at(-K / 2.0 - 0.5 - c); nb++; }
    return 10 * std::log10(inb / (std::max(up, lo) / nb));
}

struct PaPoint { double ibo, pout, shoulder, merPa; };
// The smallest back-off meeting both limits (bisection on each, 0.05 dB).
static PaPoint findBackoff(const Sig& s, const Bb& bb, const std::vector<std::vector<std::vector<cf>>>& Ytx, double pw, double needMer, double shLimit) {
    auto okAt = [&](double ibo, PaPoint* pp) {
        PaPoint p{ibo, 0, 0, 0};
        const Bb o = rapp(bb, ibo, pw, &p.pout);
        p.shoulder = shoulderDbc(s, o);
        p.merPa = mer(s, demod(s, o), Ytx, false);
        if (pp) *pp = p;
        return p.shoulder >= shLimit && p.merPa >= needMer;
    };
    double lo = -6, hi = 20;
    if (!okAt(hi, nullptr)) return PaPoint{99, -99, 0, 0};
    while (hi - lo > 0.05) { const double m = 0.5 * (lo + hi); if (okAt(m, nullptr)) hi = m; else lo = m; }
    PaPoint p;
    okAt(hi, &p);
    return p;
}

// Receiver: superframes decoded (base level, every level) of a real passband signal at a band SNR referenced to its own mean power.
static void receive(const Sig& s, const std::vector<float>& tx, double snrDb, uint64_t seed, int* base, int* full) {
    const OfdmLayout L(s.oc);
    std::vector<float> x(4000 * (size_t)s.p->sampleRate / 48000, 0.f);
    x.insert(x.end(), tx.begin(), tx.end());
    x.insert(x.end(), (size_t)L.frameSamples(), 0.f);
    double e = 0;
    for (float v : tx) e += (double)v * v;
    kaalmtest::Rng rng(seed);
    kaalmtest::Watterson w; w.fs = s.p->sampleRate; w.fading = false;
    const std::vector<float> y = kaalmtest::applyChannel(x, w, snrDb, L.bandwidthHz(), rng, e / (double)tx.size());
    KaalmReceiver rx(s.p->id);
    rx.selectSlot(0);
    for (size_t i = 0; i < y.size(); i += 4800) rx.feed(y.data() + i, std::min<size_t>(4800, y.size() - i));
    *base = (int)rx.status().slots[0].levelOkCount[0];
    *full = (int)rx.status().slots[0].levelOkCount[s.p->numLevels - 1];
}

static double lossDb(double snrTh, double merDb) {   // threshold loss of an added distortion at MER merDb
    const double r = std::pow(10.0, (snrTh - merDb) / 10);
    return r >= 1 ? 99 : -10 * std::log10(1 - r);
}

int main() {
    const bool quick = std::getenv("KAALM_PAPR_QUICK") != nullptr;
    const std::vector<ProfileId> ids = {ProfileId::Layered2x24, widthProfileId(1, 0, SignalVariant::Strong), widthProfileId(1, 1, SignalVariant::Weak), ProfileId::Audio1x8};
    const int U = 4, SF = quick ? 3 : 6;
    for (ProfileId id : ids) {
        std::vector<float> gen;
        const Sig s = buildSig(id, SF, &gen);
        const OfdmLayout L(s.oc);
        const int cp = s.oc.cpLen;
        const bool low = s.oc.bitsPerCell <= 4;   // QPSK / 16-QAM: ACE + the 5.5 dB clip
        auto ace = [&](const char* nm, int wola) { Method m{nm}; m.aceIters = 6; m.preAbs = true; m.wola = wola; m.wolaHead = cp / 8; if (low) { m.clipDb = 5.5f; m.iters = 4; } return m; };
        std::vector<Method> ms;
        { Method m{"none"}; m.clip = false; ms.push_back(m); }
        ms.push_back(Method{"today"});
        ms.push_back(ace("ace", 0));
        { Method m{"wola3/8"}; m.wola = cp * 3 / 8; m.wolaHead = cp / 8; ms.push_back(m); }
        { Method m{"wola5/8"}; m.wola = cp * 5 / 8; m.wolaHead = cp / 8; ms.push_back(m); }
        ms.push_back(ace("ace+wola3/8", cp * 3 / 8));   // what the generator sends
        ms.push_back(ace("ace+wola5/8", cp * 5 / 8));
        // threshold of today's signal (no amplifier): lowest band SNR (0.5 dB steps) at which every level of every superframe decodes
        const std::vector<float> today = modulate(s, ms[1]);
        const std::vector<float> cur = modulate(s, ms[5]);
        double maxd = 0;
        for (size_t i = 0; i < gen.size(); i++) maxd = std::max(maxd, (double)std::fabs(gen[i] - cur[i]));
        double th = s.p->fullThresholdDb > 0 ? s.p->fullThresholdDb + 3.5 : 15;
        if (!quick) {
            int b, f;
            for (double snr = th - 3; snr < th + 10; snr += 0.5) {
                receive(s, today, snr, 5, &b, &f);
                if (f >= s.frames) { th = snr; break; }
            }
        }
        printf("\n== %s: %d carriers, %.0f Hz wide, fs %d, %d bits/cell, %d levels, %d superframes; copy vs generator max diff %.2g; threshold %.1f dB band SNR\n",
               s.p->name, s.oc.numCarriers, L.bandwidthHz(), s.p->sampleRate, s.oc.bitsPerCell, s.p->numLevels, s.frames, maxd, th);
        const double needMer = th + 11.7;   // amplifier loss <= 0.3 dB
        std::vector<std::vector<std::vector<cf>>> Xn = s.X;
        double base[2] = {0, 0}, mer0 = 0, shLimit = 40;
        for (size_t mi = 0; mi < ms.size(); mi++) {
            const std::vector<float> tx = mi == 1 ? today : modulate(s, ms[mi]);
            const Bb b1 = toBaseband(s, tx, 1);
            const double pp = papr999(b1.z, b1.n);
            const auto Ytx1 = demod(s, b1);
            const double merM = mer(s, Ytx1, Xn, true);
            if (mi == 1) mer0 = merM;
            const Bb bb = toBaseband(s, tx, U);
            const auto Ytx = demod(s, bb);
            const double shLin = shoulderDbc(s, bb);
            if (mi == 1) shLimit = std::min(40.0, shLin - 1);
            printf("%-12s linear shoulder %4.1f dBc (limit %4.1f)\n", "", shLin, shLimit);
            printf("%-12s PAPR %5.2f dB  MER %5.1f dB  method loss vs today %+5.2f dB |", ms[mi].name, pp, merM, lossDb(th, merM) - lossDb(th, mer0));
            std::vector<float> rxTx;
            for (int pi = 0; pi < 2; pi++) {
                const double pw = pi ? 3 : 2;
                const PaPoint op = findBackoff(s, bb, Ytx, pw, needMer, shLimit);
                if (mi == 1) base[pi] = op.pout;
                printf(" p=%.0f: IBO %5.2f Pout %6.2f (%+5.2f) sh %4.1f merPA %4.1f |", pw, op.ibo, op.pout, op.pout - base[pi], op.shoulder, op.merPa);
                if (pi == 0 && !quick) { double d; rxTx = toPassband(s, rapp(bb, op.ibo, pw, &d)); }
            }
            if (!quick) {   // real receiver through the p = 2 amplifier at its back-off: at threshold and 0.5 dB under it, two seeds
                int b0 = 0, f0 = 0, b1c = 0, f1 = 0;
                for (uint64_t sd : {11ull, 12ull}) {
                    int b, f;
                    receive(s, rxTx, th, sd, &b, &f); b0 += b; f0 += f;
                    receive(s, rxTx, th - 0.5, sd, &b, &f); b1c += b; f1 += f;
                }
                printf(" rx@th base %d full %d, @th-0.5 base %d full %d (of %d)", b0, f0, b1c, f1, 2 * s.frames);
            }
            printf("\n");
            fflush(stdout);
        }
    }
    return 0;
}
