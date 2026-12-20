// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// Test channel for KA-NARROW: lead silence, carrier offset, AWGN referred to 2500 Hz (power 1 signal), optional HF fading.
#pragma once
#include "dect2/narrow/narrow.h"
#include <cmath>
#include <random>
namespace nt {
using dect2::narrow::cf;
inline std::vector<cf> channel(const std::vector<cf>& s, size_t lead, size_t tail, double offHz, double snrDb, std::mt19937& g) {
    std::vector<cf> y(lead + s.size() + tail);
    double e = 0; for (auto& v : s) e += std::norm(v);
    const double pw = e / s.size();
    for (size_t i = 0; i < s.size(); i++) { const double ph = 2 * 3.14159265358979 * offHz * (double)(lead + i) / 48000.0; y[lead + i] = s[i] * cf((float)std::cos(ph), (float)std::sin(ph)); }
    const double noise = pw * 48000.0 / 2500.0 / std::pow(10.0, snrDb / 10.0);
    std::normal_distribution<float> nd(0.f, (float)std::sqrt(noise / 2));
    for (auto& v : y) v += cf(nd(g), nd(g));
    return y;
}
// one Rayleigh tap (Gaussian Doppler, spread = 2 sigma in Hz) at 48 kHz
inline std::vector<cf> tap(size_t n, double spreadHz, double power, std::mt19937& rng) {
    const double rate = 200.0, st = 1.0 / (2 * 3.14159265358979 * (spreadHz / 2)) * rate;
    const int half = (int)std::ceil(4 * st);
    std::vector<double> h(2 * half + 1); double e = 0;
    for (int i = -half; i <= half; i++) { h[i + half] = std::exp(-0.5 * i * i / (st * st)); e += h[i + half] * h[i + half]; }
    for (auto& v : h) v /= std::sqrt(e);
    const size_t m = (size_t)(n / (48000.0 / rate)) + 3;
    std::normal_distribution<double> g(0.0, std::sqrt(power / 2));
    std::vector<std::complex<double>> w(m + h.size());
    for (auto& v : w) v = {g(rng), g(rng)};
    std::vector<cf> slow(m);
    for (size_t i = 0; i < m; i++) { std::complex<double> a = 0; for (size_t j = 0; j < h.size(); j++) a += h[j] * w[i + j]; slow[i] = cf((float)a.real(), (float)a.imag()); }
    std::vector<cf> out(n);
    for (size_t i = 0; i < n; i++) { const double p = i * rate / 48000.0; const size_t k = (size_t)p; const float u = (float)(p - k); out[i] = (1 - u) * slow[k] + u * slow[k + 1]; }
    return out;
}
inline std::vector<cf> watterson(const std::vector<cf>& x, double delayMs, double spreadHz, std::mt19937& rng) {
    const auto a = tap(x.size(), spreadHz, 0.5, rng), b = tap(x.size(), spreadHz, 0.5, rng);
    const size_t d = (size_t)std::lround(delayMs * 48.0);
    std::vector<cf> y(x.size());
    for (size_t i = 0; i < x.size(); i++) y[i] = a[i] * x[i] + (i >= d ? b[i] * x[i - d] : cf(0, 0));
    return y;
}
}  // namespace nt
