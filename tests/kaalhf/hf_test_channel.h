// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Test channel for KAAL-HF: lead time, frequency offset, AWGN referred to 2500 Hz, at 48 kHz.
#pragma once
#include "dect2/kaalhf/kaalhf.h"
#include <cmath>
#include <random>
#include <vector>

namespace khf_test {
using dect2::kaalhf::cf;

// Mean |x|^2 of the body (after the V) of an air-rate burst.
inline double bodyPower(const std::vector<cf>& air) {
    double e = 0;
    size_t n = 0;
    for (size_t i = (size_t)dect2::kaalhf::kVLen * dect2::kaalhf::kDecim; i < air.size(); i++, n++) e += std::norm(air[i]);
    return n ? e / n : 1.0;
}

// lead zeros, burst, tail zeros; offset Hz; AWGN so that body power / noise power in 2500 Hz = snrDb. refPower: the body power.
inline std::vector<cf> channel(const std::vector<cf>& air, size_t lead, size_t tail, double offsetHz, double snrDb, double refPower,
                               std::mt19937& rng) {
    std::vector<cf> y(lead + air.size() + tail, cf(0, 0));
    const double w = 2 * 3.14159265358979323846 * offsetHz / dect2::kaalhf::kFsAir;
    for (size_t i = 0; i < air.size(); i++) {
        const double ph = w * (double)(lead + i);
        y[lead + i] = air[i] * cf((float)std::cos(ph), (float)std::sin(ph));
    }
    const double noise = refPower * dect2::kaalhf::kFsAir / 2500.0 / std::pow(10.0, snrDb / 10.0);
    std::normal_distribution<float> g(0.f, (float)std::sqrt(noise / 2));
    for (auto& v : y) v += cf(g(rng), g(rng));
    return y;
}

// ---- HF fading (Watterson: two equal paths, each a complex Gaussian process with a Gaussian Doppler spectrum) ----
struct Fading { double delayMs = 0, spreadHz = 0; };   // spread = 2 sigma of the Doppler spectrum (ITU convention)
inline Fading moderate() { return {1.0, 0.5}; }
inline Fading poor() { return {2.0, 1.0}; }

// Tap gains of one path at 48 kHz for n samples, mean power `power`: white Gaussian noise at 200 Hz filtered by a Gaussian of
// standard deviation spread/2 Hz, then linearly interpolated.
inline std::vector<cf> fadingTap(size_t n, double spreadHz, double power, std::mt19937& rng) {
    const double rate = 200.0, sf = spreadHz / 2, st = 1.0 / (2 * 3.14159265358979323846 * sf) * rate;   // sigma in taps
    const int half = (int)std::ceil(4 * st);
    std::vector<double> h(2 * half + 1);
    double e = 0;
    for (int i = -half; i <= half; i++) { h[i + half] = std::exp(-0.5 * i * i / (st * st)); e += h[i + half] * h[i + half]; }
    for (auto& v : h) v /= std::sqrt(e);
    const size_t m = (size_t)(n / (dect2::kaalhf::kFsAir / rate)) + 3;
    std::normal_distribution<double> g(0.0, std::sqrt(power / 2));
    std::vector<std::complex<double>> w(m + h.size());
    for (auto& v : w) v = {g(rng), g(rng)};
    std::vector<cf> slow(m);
    for (size_t i = 0; i < m; i++) {
        std::complex<double> a = 0;
        for (size_t j = 0; j < h.size(); j++) a += h[j] * w[i + j];
        slow[i] = cf((float)a.real(), (float)a.imag());
    }
    std::vector<cf> out(n);
    const double step = rate / dect2::kaalhf::kFsAir;
    for (size_t i = 0; i < n; i++) {
        const double p = i * step;
        const size_t k = (size_t)p;
        const float u = (float)(p - k);
        out[i] = (1 - u) * slow[k] + u * slow[k + 1];
    }
    return out;
}

// Two-path Watterson channel on an air-rate signal (output as long as the input; the echo of the last delay samples is cut).
inline std::vector<cf> watterson(const std::vector<cf>& x, const Fading& f, std::mt19937& rng) {
    if (f.spreadHz <= 0) return x;
    const auto a = fadingTap(x.size(), f.spreadHz, 0.5, rng), b = fadingTap(x.size(), f.spreadHz, 0.5, rng);
    const size_t d = (size_t)std::lround(f.delayMs * 1e-3 * dect2::kaalhf::kFsAir);
    std::vector<cf> y(x.size());
    for (size_t i = 0; i < x.size(); i++) y[i] = a[i] * x[i] + (i >= d ? b[i] * x[i - d] : cf(0, 0));
    return y;
}

// Clock error: the receiver's samples are taken (1 + ppm 1e-6) apart in the sender's time (cubic Lagrange interpolation).
inline std::vector<cf> clock(const std::vector<cf>& x, double ppm) {
    if (ppm == 0) return x;
    const double r = 1.0 + ppm * 1e-6;
    std::vector<cf> y((size_t)((x.size() - 3) / r));
    for (size_t i = 0; i < y.size(); i++) {
        const double p = i * r;
        const long k = (long)p;
        const float u = (float)(p - k);
        auto at = [&](long j) { return j >= 0 && j < (long)x.size() ? x[j] : cf(0, 0); };
        const cf xm = at(k - 1), x0 = at(k), x1 = at(k + 1), x2 = at(k + 2);
        y[i] = xm * (-u * (u - 1) * (u - 2) / 6) + x0 * ((u + 1) * (u - 1) * (u - 2) / 2) + x1 * (-(u + 1) * u * (u - 2) / 2) +
               x2 * ((u + 1) * u * (u - 1) / 6);
    }
    return y;
}

// Full test path: lead/tail silence, fading, clock, offset, AWGN (SNR against the mean body power in 2500 Hz).
inline std::vector<cf> hfChannel(const std::vector<cf>& air, size_t lead, size_t tail, const Fading& f, double ppm, double offsetHz,
                                 double snrDb, std::mt19937& rng) {
    const double ref = bodyPower(air);
    std::vector<cf> z(lead + air.size() + tail, cf(0, 0));
    std::copy(air.begin(), air.end(), z.begin() + (long)lead);
    z = clock(watterson(z, f, rng), ppm);
    return channel(z, 0, 0, offsetHz, snrDb, ref, rng);
}
}  // namespace khf_test
