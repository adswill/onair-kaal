// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// KAAL-HF shared structure, rate conversion and transmitter (see kaalhf.h for the signal).
#include "dect2/kaalhf/kaalhf.h"
#include "dect2/kaalm/ldpc_long.h"
#include "dect2/kaalm/ofdm.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>

namespace dect2::kaalhf {

namespace {
constexpr double kPi = 3.14159265358979323846;

uint64_t mix(uint64_t z) {
    z += 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
uint64_t hash(uint64_t a, uint64_t b, uint64_t c = 0, uint64_t d = 0) { return mix(mix(mix(mix(a) ^ b) ^ c) ^ d); }

struct Rng {
    uint64_t s;
    uint32_t next() { s = mix(s); return (uint32_t)(s >> 32); }
    double uni() { return next() / 4294967296.0; }
};

const SpeedParams kParams[4] = {
    {"Very weak", 45.0, 0.15f, 1.85f, 0, 8, 96, 1.00, 0x4B48A001u},
    {"Weak", 70.0, 0.70f, 1.30f, 2, 6, 96, 0.50, 0x4B48A002u},
    {"Normal", 110.0, 0.70f, 1.30f, 4, 12, 256, 0.75, 0x4B48A003u},
    {"Fast", 150.0, 0.70f, 1.30f, 4, 16, 256, 0.90, 0x4B48A004u},
};

constexpr int kPatternPeriod = 8192;   // on/off pattern repeats after this many data slots

struct Tables {
    std::array<std::vector<uint8_t>, 4> on;      // [speed][k * period + d]
    std::array<std::vector<int>, 4> perm;
    Tables() {
        for (int s = 0; s < 4; s++) {
            const SpeedParams& p = kParams[s];
            on[s].assign((size_t)kCarriers * kPatternPeriod, 1);
            if (p.bitsPerCell) {
                const double offMean = 3.5 * (1.0 - p.onFraction) / p.onFraction;
                for (int k = 0; k < kCarriers; k++) {
                    Rng r{hash(p.seed, 0xCE11, (uint64_t)k)};
                    int d = (int)(r.next() % 6);   // random phase into the first run
                    bool state = r.next() & 1;
                    int pos = 0;
                    while (pos < kPatternPeriod) {
                        int len;
                        if (state) len = 2 + (int)(r.next() % 4);
                        else len = (int)std::floor(offMean) + (r.uni() < offMean - std::floor(offMean) ? 1 : 0);
                        if (d > 0) { len = std::max(0, len - d); d = 0; }
                        for (int i = 0; i < len && pos < kPatternPeriod; i++) on[s][(size_t)k * kPatternPeriod + pos++] = state;
                        state = !state;
                    }
                }
            }
            const int n = 24 * p.ldpcZ;
            perm[s].resize(n);
            for (int i = 0; i < n; i++) perm[s][i] = i;
            Rng r{hash(p.seed, 0x1EAF)};
            for (int i = n - 1; i > 0; i--) std::swap(perm[s][i], perm[s][r.next() % (uint32_t)(i + 1)]);
        }
    }
};
const Tables& tables() { static const Tables t; return t; }

std::vector<cf> sweep(double f0Air, double f1Air, int len, float amp) {
    std::vector<cf> v(len);
    const double f0 = f0Air - kCentreHz, mu = (f1Air - f0Air) / (len / kFs);
    for (int n = 0; n < len; n++) {
        const double t = n / kFs;
        const double ph = 2 * kPi * (f0 * t + 0.5 * mu * t * t);
        v[n] = amp * cf((float)std::cos(ph), (float)std::sin(ph));
    }
    return v;
}

// Blackman windowed sinc, 48 kHz, cut-off 1750 Hz: the carriers pass, the skirts outside the voice channel are 4 dB lower than with a wider one. Sharper still costs mid-burst joins at Fast.
constexpr int kTaps = 321, kDelay = (kTaps - 1) / 2;
const std::vector<float>& lowpass() {
    static const std::vector<float> h = [] {
        std::vector<float> h(kTaps);
        const double fc = 1750.0 / kFsAir;
        double sum = 0;
        for (int i = 0; i < kTaps; i++) {
            const double m = i - kDelay;
            const double s = m == 0 ? 2 * fc : std::sin(2 * kPi * fc * m) / (kPi * m);
            const double w = 0.42 - 0.5 * std::cos(2 * kPi * i / (kTaps - 1)) + 0.08 * std::cos(4 * kPi * i / (kTaps - 1));
            h[i] = (float)(s * w);
            sum += s * w;
        }
        for (float& v : h) v = (float)(v / sum);
        return h;
    }();
    return h;
}
}  // namespace

const SpeedParams& params(Speed s) { return kParams[(int)s]; }
int frameInfoBytes(Speed s) { return params(s).ldpcKb * params(s).ldpcZ / 8; }
int framePayloadBytes(Speed s) { return frameInfoBytes(s) - 4; }

std::vector<int> crackleSchedule(Speed s, int nSlots) {
    std::vector<int> v;
    Rng r{hash(params(s).seed, 0xC7AC)};
    for (int p = 0; p < nSlots; p += 8 + (int)(r.next() % 11)) v.push_back(p);
    return v;
}
bool isCrackleSlot(Speed s, int slot) {
    const auto v = crackleSchedule(s, slot + 1);
    return !v.empty() && v.back() == slot;
}
int pilotOffset(Speed s, int k) { return (int)(hash(params(s).seed, 0x9170, (uint64_t)k) & 3); }
float pilotSign(Speed s, int k, int d) { return (hash(params(s).seed, 0x9171, (uint64_t)k, (uint64_t)d) & 1) ? -1.f : 1.f; }
bool isPilot(Speed s, int k, int d) { return (k % 2) == 0 && (d + pilotOffset(s, k)) % 4 == 0; }
bool cellOn(Speed s, int k, int d) { return tables().on[(int)s][(size_t)k * kPatternPeriod + (size_t)(d % kPatternPeriod)] != 0; }
int specRot(Speed s, int speck, int g) { return (int)(hash(params(s).seed, 0x5DEC, (uint64_t)speck, (uint64_t)g) & 7); }
const std::vector<int>& interleaver(Speed s) { return tables().perm[(int)s]; }
uint8_t whiten(int bitIndex) { return (uint8_t)(hash(0x3A11, (uint64_t)bitIndex) & 1); }

uint16_t crc16(const uint8_t* p, size_t n) {
    uint16_t c = 0xFFFF;
    for (size_t i = 0; i < n; i++) {
        c ^= (uint16_t)(p[i] << 8);
        for (int b = 0; b < 8; b++) c = (c & 0x8000) ? (uint16_t)((c << 1) ^ 0x1021) : (uint16_t)(c << 1);
    }
    return c;
}

std::vector<cf> vDownSweep() { return sweep(kSweepHiHz, kSweepLoHz, kVPart, 1.f); }
std::vector<cf> vUpSweep() { return sweep(kSweepLoHz, kSweepHiHz, kVPart, 1.f); }
std::vector<cf> vTone() { return sweep(kToneHz, kToneHz, kVPart, 1.f); }
std::vector<cf> crackleChirp() { return sweep(kCrackleLoHz, kCrackleHiHz, kCrackleLen, 1.f); }
float buzzGain(Speed s, double t) {
    const SpeedParams& p = params(s);
    const double ph = p.buzzHz * t;
    return p.buzzLo + (p.buzzHi - p.buzzLo) * (float)(ph - std::floor(ph));
}

std::vector<cf> interpolateToAir(const std::vector<cf>& x) {
    const auto& h = lowpass();
    std::vector<cf> y(x.size() * kDecim);
    for (size_t m = 0; m < y.size(); m++) {
        // y[m] = 10 * sum_j h[j] u[m + kDelay - j], u nonzero at multiples of 10
        const long base = (long)m + kDelay;
        long j0 = base % kDecim;
        cf acc(0, 0);
        for (long j = j0; j < kTaps; j += kDecim) {
            const long i = (base - j) / kDecim;
            if (i >= 0 && i < (long)x.size()) acc += h[j] * x[i];
        }
        const double ph = 2 * kPi * kCentreHz * (double)(m % 480) / kFsAir;   // 1600 Hz repeats every 30 samples; 480 keeps it exact
        y[m] = (float)kDecim * acc * cf((float)std::cos(ph), (float)std::sin(ph));
    }
    return y;
}

std::vector<cf> decimateFromAir(const cf* x, size_t n) {
    const auto& h = lowpass();   // symmetric: x[c - 160] and x[c + 160] share a tap
    // shift down by 1600 Hz first (period 30 samples); planar copy with kDelay zeros on each side
    std::array<cf, 30> rot;
    for (int i = 0; i < 30; i++) {
        const double ph = -2 * kPi * kCentreHz * i / kFsAir;
        rot[i] = cf((float)std::cos(ph), (float)std::sin(ph));
    }
    std::vector<cf> out(n / kDecim);
    if (out.empty()) return out;
    const size_t span = (out.size() - 1) * (size_t)kDecim + 1;   // samples under the first and last taps: 0 .. span - 1
    const size_t total = span + 2 * (size_t)kDelay;
    std::vector<float> pr(total, 0.f), pi(total, 0.f);
    for (size_t m = 0; m < span + (size_t)kDelay && m < n; m++) {
        const cf v = x[m] * rot[m % 30];
        pr[(size_t)kDelay + m] = v.real();
        pi[(size_t)kDelay + m] = v.imag();
    }
    const float* __restrict hh = h.data();
    for (size_t i = 0; i < out.size(); i++) {
        const float* __restrict a = pr.data() + i * kDecim;   // sample m = i * kDecim + k - kDelay sits at a[k]
        const float* __restrict b = pi.data() + i * kDecim;
        float sr = hh[kDelay] * a[kDelay], si = hh[kDelay] * b[kDelay];
        float tr = 0.f, ti = 0.f;
        for (int k = 0; k < kDelay; k++) {
            tr += hh[k] * (a[k] + a[kTaps - 1 - k]);
            ti += hh[k] * (b[k] + b[kTaps - 1 - k]);
        }
        out[i] = cf(sr + tr, si + ti);
    }
    return out;
}

std::vector<std::vector<uint8_t>> KaalHfModulator::frames(const std::vector<uint8_t>& data) const {
    const int P = framePayloadBytes(s_), K = frameInfoBytes(s_);
    std::vector<uint8_t> d = data;
    d.push_back(0x80);
    while (d.size() % P) d.push_back(0);
    const size_t nf = d.size() / P;
    std::vector<std::vector<uint8_t>> out(nf, std::vector<uint8_t>(K));
    for (size_t f = 0; f < nf; f++) {
        auto& b = out[f];
        b[0] = (uint8_t)f;
        b[1] = f + 1 == nf ? 0x80 : 0x00;
        std::copy(d.begin() + f * P, d.begin() + (f + 1) * P, b.begin() + 2);
        const uint16_t c = crc16(b.data(), K - 2);
        b[K - 2] = (uint8_t)(c >> 8);
        b[K - 1] = (uint8_t)c;
    }
    return out;
}

std::vector<cf> KaalHfModulator::modulateInternal(const std::vector<uint8_t>& data) const {
    const SpeedParams& p = params(s_);
    const kaalm::LdpcLong code(p.ldpcKb, p.ldpcZ, 1);
    const int n = code.n(), k = code.k();
    const auto& perm = interleaver(s_);
    const auto fr = frames(data);

    // interleaved codeword bit streams, one after the other
    std::vector<std::vector<uint8_t>> tx;
    for (const auto& f : fr) {
        std::vector<uint8_t> info(k), cw(n), t(n);
        for (int i = 0; i < k; i++) info[i] = (uint8_t)(((f[i / 8] >> (7 - i % 8)) & 1) ^ whiten(i));
        code.encode(info.data(), cw.data());
        for (int j = 0; j < n; j++) t[perm[j]] = cw[j];
        tx.push_back(std::move(t));
    }

    // data slots (useful + prefix), unscaled
    std::vector<std::vector<cf>> slots;
    if (p.bitsPerCell == 0) {
        const int specks = n / 12;
        std::array<double, 3> phase{0, 0, 0};
        for (size_t c = 0; c < tx.size(); c++)
            for (int sp = 0; sp < specks; sp++) {
                const int speck = (int)c * specks + sp;
                std::vector<cf> buf(4 * kSlot, cf(0, 0));
                for (int g = 0; g < 3; g++) {
                    const uint8_t* b = &tx[c][12 * sp + 4 * g];
                    const int i = ((b[0] << 2 | b[1] << 1 | b[2]) + specRot(s_, speck, g)) & 7;
                    const double fc = carrierHz(3 * i + g) - kCentreHz;
                    const double dir = b[3] ? -1.0 : 1.0;
                    for (int m = 0; m < 4 * kSlot; m++) {
                        const double f = fc + dir * (-90.0 + 180.0 * (m + 0.5) / (4 * kSlot));
                        phase[g] += 2 * kPi * f / kFs;
                        buf[m] += (float)(1.0 / std::sqrt(3.0)) * cf((float)std::cos(phase[g]), (float)std::sin(phase[g]));
                    }
                    phase[g] = std::fmod(phase[g], 2 * kPi);
                }
                for (int q = 0; q < 4; q++) slots.emplace_back(buf.begin() + q * kSlot, buf.begin() + (q + 1) * kSlot);
            }
    } else {
        const int bps = p.bitsPerCell, cellsPerCw = n / bps;
        int d = 0;
        for (const auto& t : tx) {
            int c = 0;
            while (c < cellsPerCw) {
                std::array<cf, kCarriers> X{};
                for (int kk = 0; kk < kCarriers; kk++) {
                    if (isPilot(s_, kk, d)) X[kk] = cf((float)std::sqrt(2.0) * pilotSign(s_, kk, d), 0);
                    else if (cellOn(s_, kk, d) && c < cellsPerCw) { X[kk] = kaalm::qamMap(&t[(size_t)c * bps], bps); c++; }
                }
                std::vector<cf> sl(kSlot);
                for (int m = 0; m < kSlot; m++) {
                    cf acc(0, 0);
                    for (int kk = 0; kk < kCarriers; kk++) {
                        if (X[kk] == cf(0, 0)) continue;
                        const double ph = 2 * kPi * (carrierHz(kk) - kCentreHz) * (m - kCp) / kFs;
                        acc += X[kk] * cf((float)std::cos(ph), (float)std::sin(ph));
                    }
                    sl[m] = acc;
                }
                slots.push_back(std::move(sl));
                d++;
            }
        }
    }
    double e = 0;
    for (const auto& sl : slots) for (const cf& v : sl) e += std::norm(v);
    const float scale = (float)(1.0 / std::sqrt(e / std::max<size_t>(1, slots.size() * kSlot)));

    // body: crackles on the schedule, data slots between them
    const int D = (int)slots.size();
    const auto sched = crackleSchedule(s_, 2 * D + 64);
    const auto chirp = crackleChirp();
    std::vector<cf> out(kVLen, cf(0, 0));
    const auto dn = vDownSweep(), up = vUpSweep(), tone = vTone();
    for (int i = 0; i < kVPart; i++) {
        out[i] = kVAmp * dn[i];
        out[kVPart + i] = kVAmp * up[i];
        out[2 * kVPart + i] = kVAmp * tone[i];
    }
    int d = 0, slot = 0;
    size_t ci = 0;
    while (d < D) {
        const size_t base = out.size();
        out.resize(base + kSlot, cf(0, 0));
        if (ci < sched.size() && sched[ci] == slot) {
            for (int i = 0; i < kCrackleLen; i++) out[base + kCrackleLead + i] = kCrackleAmp * chirp[i];
            ci++;
        } else {
            for (int m = 0; m < kSlot; m++)
                out[base + m] = scale * buzzGain(s_, (double)(base + m) / kFs) * slots[d][m];
            d++;
        }
        slot++;
    }
    lay_.bodySlots = slot;
    lay_.dataSlots = D;
    lay_.codewords = (int)tx.size();
    return out;
}

}  // namespace dect2::kaalhf
