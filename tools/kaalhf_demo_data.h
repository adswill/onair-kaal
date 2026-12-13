// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The demo files' data, shared by kaalhf_demo (writes them) and kaalhf_rx --check (compares the decoded payload).
#pragma once
#include "dect2/kaalhf/kaalhf.h"
#include <random>
#include <vector>

constexpr size_t kDemoTotal = 48000 * 20, kDemoLead = 24000;

// The most frames that fit in 19 s, from rng (mt19937(100 + speed index)); air: the burst, frames: how many. Returns the data.
inline std::vector<uint8_t> demoData(dect2::kaalhf::Speed s, std::mt19937& rng, std::vector<dect2::kaalhf::cf>& air, int& frames) {
    using namespace dect2::kaalhf;
    const int P = framePayloadBytes(s);
    int nf = 1;
    std::vector<uint8_t> data;
    air.clear();
    frames = 0;
    for (;;) {
        std::vector<uint8_t> d((size_t)nf * P - 1);
        for (auto& b : d) b = (uint8_t)rng();
        auto a = KaalHfModulator(s).modulate(d);
        if (kDemoLead + a.size() > kDemoTotal - 24000 && !air.empty()) break;
        air = std::move(a);
        data = std::move(d);
        frames = nf;
        if (kDemoLead + air.size() > kDemoTotal - 24000) break;
        nf++;
    }
    return data;
}
