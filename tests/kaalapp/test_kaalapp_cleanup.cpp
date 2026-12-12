// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The sound clean-up chain switched on with every stage off must pass the sound through (it read no input and wrote no output: garbage).
// The tone detector of the audio control must follow a rate change.
#include "dect2/audio/audio_cleanup.h"
#include <cmath>
#include <cstdio>
#include <vector>

#define CHECK(x) do { if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); return 1; } } while (0)

int main() {
    using namespace dect2;
    AudioCleanupConfig cfg;
    AudioCleanupSettings s;
    s.master = true;
    cfg.set(s);
    AudioCleanup c;
    c.setConfig(&cfg);
    c.prepare(48000);
    std::vector<float> in(2 * 512), scratch(2 * AudioCleanup::kMaxChunk, 0.f);
    double ein = 0, eout = 0, ediff = 0;
    for (int b = 0; b < 200; b++) {
        for (int i = 0; i < 512; i++) { const float v = 0.3f * (float)std::sin(2 * M_PI * 1000.0 * (b * 512 + i) / 48000.0); in[2 * i] = v; in[2 * i + 1] = v; }
        bool active = false;
        const float* out = c.process(in.data(), 512, scratch.data(), &active);
        if (b < 150) continue;   // past the switch-on ramp
        CHECK(active);
        for (int i = 0; i < 1024; i++) { ein += in[i] * in[i]; eout += out[i] * out[i]; }
        for (int i = 0; i < 1024; i++) ediff += (out[i] - in[i]) * (out[i] - in[i]);
    }
    std::printf("in %.3f out %.3f diff %.4f\n", ein, eout, ediff);
    CHECK(std::fabs(eout / ein - 1.0) < 0.1);
    CHECK(ediff < 0.05 * ein || c.latencySamples() > 0);
    std::printf("ok\n");
    return 0;
}
