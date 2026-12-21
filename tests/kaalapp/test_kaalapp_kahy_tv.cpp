// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// KAHY-TV (v6): a short generated clip -> the sender (prepared, four levels) -> AWGN at 20 dB -> the lane: pictures are shown at level 2 or better.
#include "kahy_lane.h"
#include "kahy_tx.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <thread>
#include <unistd.h>
static int fails = 0;
#define CHECK(c, m) do { if (!(c)) { std::printf("FAIL: %s\n", m); fails++; } } while (0)
static std::string makeClip() {   // a short generated clip with a tone, so the pre-encode is fast
    char tpl[] = "/tmp/kahytestXXXXXX"; const char* d = mkdtemp(tpl); const std::string f = std::string(d ? d : "/tmp") + "/clip.mkv";
    const std::string c = "ffmpeg -nostdin -loglevel error -f lavfi -i testsrc2=size=768x432:rate=30 -f lavfi -i sine=frequency=440:sample_rate=48000 -t 6 -c:v libx264 -preset ultrafast -c:a aac " + f + " 2>/dev/null";
    return std::system(c.c_str()) == 0 ? f : "";
}

int main() {
    std::string why;
    if (!KahyTx::toolsPresent(why)) { std::printf("SKIP: %s\n", why.c_str()); return 0; }
    const std::string clip = makeClip();
    if (clip.empty()) { std::printf("FAIL: no clip\n"); return 1; }
    KahyTx::Settings s; s.file = clip; s.loop = false; s.maxSec = 6;
    KahyTx tx(s);
    if (!tx.start()) { std::printf("FAIL: sender: %s\n", tx.message().c_str()); return 1; }
    kaalapp::KahyLane lane;
    lane.setPlay(1.f, true, true);
    lane.configure(KahyTx::kRate);
    std::mt19937 rng(7);
    std::normal_distribution<float> g(0.f, 1.f);
    const float sigma = std::sqrt(std::pow(10.f, -2.0f) / 2.f);   // 20 dB against the signal's RMS of 1
    std::vector<std::complex<float>> buf(51200);
    const auto t0 = std::chrono::steady_clock::now();
    long total = 0; int bestLevel = -1;
    while (std::chrono::steady_clock::now() - t0 < std::chrono::seconds(40)) {
        const size_t n = tx.read(buf.data(), buf.size());
        if (n) { for (size_t i = 0; i < n; i++) buf[i] += std::complex<float>(g(rng) * sigma, g(rng) * sigma); lane.feed(buf.data(), n); total += (long)n; }
        else std::this_thread::sleep_for(std::chrono::milliseconds(20));
        const auto v = lane.view();
        bestLevel = std::max(bestLevel, v.kahyLevel);
        if (v.shown >= 60) break;
    }
    lane.flush();
    const auto v = lane.view();
    std::printf("samples %ld, frames %ld, pictures shown %ld (%dx%d), level %d (best %d), SNR %.1f dB\n", total, v.frames, v.shown, v.w, v.h, v.kahyLevel, bestLevel, v.snrDb);
    CHECK(v.shown >= 30 && v.w == 768 && v.h == 432, "pictures shown");
    CHECK(bestLevel >= 2, "level 2 or better at 20 dB");
    tx.stop();
    std::printf(fails ? "FAILED\n" : "OK\n");
    return fails ? 1 : 0;
}
