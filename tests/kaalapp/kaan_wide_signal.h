// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// A KAAN stereo signal for the tests, made by the KAAN library.
#pragma once
#include <complex>
#include <kaan/stereo.h>
#include <vector>

struct KaanTone { double hz, level; };   // per side; loud(t) scales everything
inline std::vector<std::complex<float>> kaanWideSignal(const std::vector<KaanTone> tones[2], double (*loud)(double), double seconds, double rate, double clockPpm = 0) {
    std::vector<kaan::StereoTone> all;
    for (int side = 0; side < 2; side++) for (const KaanTone& t : tones[side]) all.push_back({side, t.hz, t.level});
    std::vector<std::complex<float>> out((size_t)(seconds * rate));
    kaan::stereoTestSignal(all.data(), (int)all.size(), loud, rate, clockPpm, out.data(), out.size());
    return out;
}
