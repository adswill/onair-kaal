// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// Test and bench helpers: deterministic AWGN and HF-style fading. SNR = peak tone power (1) against the noise power in 2.5 kHz.
#pragma once
#include "dect2/kacw/kacw.h"
#include <cmath>
#include <random>

namespace kacwtest {
using dect2::kacw::cf;

inline std::vector<cf> awgn(std::vector<cf> x, double snrDb, unsigned seed, double leadSec = 1.0, double tailSec = 1.0) {
    const double var = 48000.0 / (2500.0 * std::pow(10.0, snrDb / 10));   // complex variance per sample over 48 kHz
    std::mt19937 g(seed);
    std::normal_distribution<double> nd(0, std::sqrt(var / 2));
    std::vector<cf> y((size_t)(leadSec * 48000), cf(0, 0));
    y.insert(y.end(), x.begin(), x.end());
    y.resize(y.size() + (size_t)(tailSec * 48000), cf(0, 0));
    for (auto& v : y) v += cf((float)nd(g), (float)nd(g));
    return y;
}

// Two equal paths 2 ms apart, each Rayleigh with about dopHz of Doppler spread (gaussian-ish, one-pole filtered), unit mean power.
inline std::vector<cf> fade(const std::vector<cf>& x, double dopHz, unsigned seed, double delaySec = 0.002) {
    std::mt19937 g(seed);
    std::normal_distribution<double> nd(0, 1);
    const int d = (int)(delaySec * 48000);
    const double a = std::exp(-2 * 3.14159265358979 * dopHz / 48000.0);
    const double gain = std::sqrt((1 - a * a) / 2 / 2 * 1.0);   // per path, per component, unit power after the one-pole filter
    std::complex<double> h[2] = {{0, 0}, {0, 0}};
    for (int k = 0; k < 2; k++) h[k] = {nd(g) * std::sqrt(0.25), nd(g) * std::sqrt(0.25)};
    std::vector<cf> y(x.size() + d, cf(0, 0));
    for (size_t i = 0; i < y.size(); i++) {
        for (int k = 0; k < 2; k++) h[k] = h[k] * a + std::complex<double>(nd(g), nd(g)) * (gain * std::sqrt(2.0) * 0.5);
        std::complex<double> s = 0;
        if (i < x.size()) s += h[0] * std::complex<double>(x[i].real(), x[i].imag());
        if (i >= (size_t)d && i - d < x.size()) s += h[1] * std::complex<double>(x[i - d].real(), x[i - d].imag());
        y[i] = cf((float)s.real(), (float)s.imag());
    }
    return y;
}
}  // namespace kacwtest
