// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// KAAN-Voice through the app's lane: a speech-like signal at 48 kHz -> the library's sender -> AWGN at 10 dB -> KvoiceLane. Must lock and give a decoded sound
// that follows the sent one (correlation of the envelopes) above a threshold.
#include "../../app/kaalapp/kvoice_lane.h"
#include "kaan/voice.h"
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

int main() {
    const int fs = 48000;
    const int seconds = 14;
    std::vector<float> pcm((size_t)fs * seconds);
    std::mt19937 rng(7);
    std::normal_distribution<float> nd(0.f, 1.f);
    double ph1 = 0, ph2 = 0;
    for (size_t i = 0; i < pcm.size(); i++) {   // vowel-like: a 120 Hz pitch with two formants, a syllable envelope of about 4 Hz
        const double t = (double)i / fs;
        const double env = std::max(0.0, std::sin(2 * M_PI * 1.7 * t)) * (0.6 + 0.4 * std::sin(2 * M_PI * 4.1 * t));
        ph1 += 2 * M_PI * 120.0 / fs; ph2 += 2 * M_PI * (700.0 + 300.0 * std::sin(2 * M_PI * 0.5 * t)) / fs;
        pcm[i] = (float)(0.35 * env * (std::sin(ph2) + 0.5 * std::sin(3 * ph2 + ph1)) * (0.6 + 0.4 * std::sin(ph1)));
    }
    kaan::VoiceTx tx;
    tx.push(pcm.data(), pcm.size());
    std::vector<std::complex<float>> air(pcm.size());
    tx.pullBaseband(air.data(), air.size());
    double pwr = 0;
    for (auto& x : air) pwr += std::norm(x);
    pwr /= (double)air.size();
    const double sigma = std::sqrt(pwr / std::pow(10.0, 1.0) * 0.5 * (fs / 2400.0));   // 10 dB in the 2.4 kHz band
    for (auto& x : air) x += std::complex<float>((float)sigma * nd(rng), (float)sigma * nd(rng));
    kaalapp::KvoiceLane lane;
    lane.configure(fs);
    lane.setPlay(1.f, true, true, nullptr);   // no sound card in a test
    lane.keepSound(true);
    bool locked = false;
    for (size_t o = 0; o < air.size(); o += 4800) { lane.feed(air.data() + o, std::min<size_t>(4800, air.size() - o)); locked = locked || lane.view().on; }
    const std::vector<float> got = lane.takeSound();
    // envelope correlation (50 ms blocks) between what was sent and what came out, the latency searched
    const auto env = [](const std::vector<float>& v) { std::vector<double> e; for (size_t i = 0; i + 2400 <= v.size(); i += 2400) { double s = 0; for (size_t j = 0; j < 2400; j++) s += (double)v[i + j] * v[i + j]; e.push_back(std::sqrt(s / 2400)); } return e; };
    const std::vector<double> a = env(pcm), b = env(got);
    double best = -1;
    for (int lag = 0; lag < 60; lag++) {
        double sa = 0, sb = 0, sab = 0, saa = 0, sbb = 0; int n = 0;
        for (size_t i = 0; i + (size_t)lag < b.size() && i < a.size(); i++) { const double x = a[i], y = b[i + (size_t)lag]; sa += x; sb += y; sab += x * y; saa += x * x; sbb += y * y; n++; }
        if (n < 50) break;
        const double cov = sab / n - sa / n * sb / n, va = saa / n - sa * sa / n / n, vb = sbb / n - sb * sb / n / n;
        if (va > 0 && vb > 0) best = std::max(best, cov / std::sqrt(va * vb));
    }
    std::printf("locked %d, decoded %zu samples, envelope correlation %.3f, snr %.1f dB\n", (int)locked, got.size(), best, lane.view().snrDb);
    if (!locked) { std::printf("FAIL: no lock\n"); return 1; }
    if (got.size() < (size_t)fs * 5) { std::printf("FAIL: too little sound\n"); return 1; }
    if (best < 0.7) { std::printf("FAIL: correlation below 0.7\n"); return 1; }
    std::printf("kvoice ok\n");
    return 0;
}
