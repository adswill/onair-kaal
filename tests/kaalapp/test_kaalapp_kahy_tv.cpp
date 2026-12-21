// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// KAHY-TV: the sender's test picture and tone -> KAHY signal -> AWGN at 10 dB -> the lane: the pictures are shown and nearly every code word is whole.
#include "kahy_lane.h"
#include "kahy_tx.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <random>
#include <thread>

static int fails = 0;
#define CHECK(c, m) do { if (!(c)) { std::printf("FAIL: %s\n", m); fails++; } } while (0)

int main() {
    KahyTx::Settings s;   // no file: the test picture with a tone
    KahyTx tx(s);
    if (!tx.start()) { std::printf("FAIL: sender: %s\n", tx.message().c_str()); return 1; }
    kaalapp::KahyLane lane;
    lane.setPlay(1.f, true, true);
    lane.configure(KahyTx::kRate);
    std::mt19937 rng(7);
    std::normal_distribution<float> g(0.f, 1.f);
    const float sigma = std::sqrt(std::pow(10.f, -1.0f) / 2.f);   // 10 dB against the signal's RMS of 1
    std::vector<std::complex<float>> buf(51200);
    const auto t0 = std::chrono::steady_clock::now();
    long total = 0;
    while (std::chrono::steady_clock::now() - t0 < std::chrono::seconds(25)) {
        const size_t n = tx.read(buf.data(), buf.size());
        if (!n) { std::this_thread::sleep_for(std::chrono::milliseconds(20)); continue; }
        for (size_t i = 0; i < n; i++) buf[i] += std::complex<float>(g(rng) * sigma, g(rng) * sigma);
        lane.feed(buf.data(), n);
        total += (long)n;
        if (lane.view().pictureRev >= 30) break;
    }
    lane.flush();
    const auto v = lane.view();
    std::printf("samples %ld, frames %ld, lost code words %ld, pictures %d (%dx%d), shown %ld\n", total, v.frames, v.lost, v.pictureRev, v.w, v.h, v.shown);
    CHECK(v.frames > 20, "frames decoded");
    CHECK(v.lost * 50 <= v.frames * 13, "at most 2 percent of the code words lost at 10 dB");
    CHECK(v.pictureRev >= 10 && v.w == 640 && v.h == 360, "pictures shown");
    tx.stop();
    std::printf(fails ? "FAILED\n" : "OK\n");
    return fails ? 1 : 0;
}
