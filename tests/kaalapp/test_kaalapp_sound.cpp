// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Broadcast sound brings quiet and loud songs close together and never clips; talk-over dips the music and brings it back.
#undef NDEBUG
#include "broadcast_sound.h"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <random>

static std::vector<float> song(float level, int seconds) {
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> n(-1, 1);
    std::vector<float> x((size_t)seconds * 48000 * 2);
    for (size_t i = 0; i < x.size() / 2; i++) {
        const float t = (float)i / 48000;
        const float v = level * (std::sin(2 * 3.14159f * 90 * t) + 0.7f * std::sin(2 * 3.14159f * 800 * t) + 0.3f * n(rng)) * (std::fmod(t, 0.5f) < 0.05f ? 2.5f : 1.f);
        x[2 * i] = x[2 * i + 1] = v;
    }
    return x;
}
static double rms(const std::vector<float>& x, size_t from) {
    double s = 0;
    for (size_t i = from; i < x.size(); i++) s += (double)x[i] * x[i];
    return std::sqrt(s / (double)(x.size() - from));
}

int main() {
    double out[2];
    const float levels[2] = {0.03f, 0.5f};
    for (int k = 0; k < 2; k++) {
        std::vector<float> x = song(levels[k], 20);
        kaalapp::BroadcastSound s;
        for (size_t o = 0; o < x.size(); o += 2000) s.process(&x[o], std::min<size_t>(1000, (x.size() - o) / 2), 2);
        for (float v : x) assert(std::isfinite(v) && std::fabs(v) <= kaalapp::BroadcastSound::kCeiling + 1e-6f);
        out[k] = rms(x, x.size() / 2);
    }
    const double before = 20 * std::log10(0.5 / 0.03), after = 20 * std::log10(out[1] / out[0]);
    std::printf("quiet and loud song: %.1f dB apart, %.1f dB after\n", before, after);
    assert(std::fabs(after) < 7);
    std::vector<float> silence(96000, 0.f);
    kaalapp::BroadcastSound s;
    s.process(silence.data(), 48000, 2);
    assert(rms(silence, 0) == 0);

    std::vector<float> music(48000 * 3, 0.5f), mic(48000 * 3 * 2, 0.f);   // mono music
    kaalapp::TalkOver t;
    t.mix(music.data(), mic.data(), 48000, 1, true);
    assert(std::fabs(music[47999] - 0.1f) < 0.01f);                       // dipped
    t.mix(music.data() + 48000, mic.data(), 96000, 1, false);
    assert(std::fabs(music.back() - 0.5f) < 1e-4f);                       // back
    std::puts("OK");
}
