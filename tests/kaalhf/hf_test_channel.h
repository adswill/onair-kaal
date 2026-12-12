// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Test channel for KAAL-HF: lead time, frequency offset, AWGN referred to 2500 Hz, at 48 kHz.
#pragma once
#include "dect2/kaalhf/kaalhf.h"
#include <cmath>
#include <random>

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
}  // namespace khf_test
