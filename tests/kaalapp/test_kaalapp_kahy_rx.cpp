// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// KAHY-TV in the Listen page's receiver: a short clip -> sender -> AWGN 20 dB -> AutoReceiver. Automatic mode shows no KAHY-TV pictures; the mode KAHY-TV
// (15) finds the signal by itself and fills the KAVL-style view with the picture level.
#include "auto_rx.h"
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

using namespace kaalapp;
int main() {
    std::string why;
    if (!KahyTx::toolsPresent(why)) { std::printf("SKIP: %s\n", why.c_str()); return 0; }
    const std::string clip = makeClip();
    if (clip.empty()) { std::printf("FAIL: no clip\n"); return 1; }
    for (int pass = 0; pass < 2; pass++) {   // pass 0: automatic mode; pass 1: KAHY-TV
        KahyTx::Settings s; s.file = clip; s.loop = false; s.maxSec = 6;
        KahyTx tx(s);
        if (!tx.start()) { std::printf("FAIL: sender: %s\n", tx.message().c_str()); return 1; }
        AutoReceiver rx;
        rx.configure(KahyTx::kRate);
        rx.setSilent(true);
        rx.setMode(pass == 0 ? 0 : 15);
        std::mt19937 rng(9); std::normal_distribution<float> g(0.f, 1.f);
        const float sigma = std::sqrt(std::pow(10.f, -2.0f) / 2.f);
        std::vector<std::complex<float>> buf(25600);
        long rev = 0; int w = 0, h = 0, level = -1; std::string name;
        const auto t0 = std::chrono::steady_clock::now();
        while (std::chrono::steady_clock::now() - t0 < std::chrono::seconds(pass == 0 ? 8 : 40) && !(pass == 1 && rev >= 30)) {
            const size_t n = tx.read(buf.data(), buf.size());
            if (!n) {   // nothing new from the sender: once it is done, keep the receiver turning over so its view is refreshed (a real radio never stops)
                if (tx.finished()) {
                    rx.flush();
                    for (size_t i = 0; i < 1024; i++) buf[i] = std::complex<float>(g(rng) * sigma, g(rng) * sigma);
                    rx.feed(buf.data(), 1024);
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            } else { for (size_t i = 0; i < n; i++) buf[i] += std::complex<float>(g(rng) * sigma, g(rng) * sigma); rx.feed(buf.data(), n); }
            const auto v = rx.viewShared();
            if (v) { rev = v->kavl.shown; w = v->kavl.w; h = v->kavl.h; name = v->stationName; level = std::max(level, v->kavl.kahyLevel); }
        }
        tx.stop();
        std::printf("pass %d: pictures %ld (%dx%d), level %d, station '%s'\n", pass, rev, w, h, level, name.c_str());
        if (pass == 0) CHECK(rev == 0, "no KAHY-TV pictures in automatic mode");
        else CHECK(rev >= 30 && w == 768 && h == 432 && name == "KAHY-TV" && level >= 2, "KAHY-TV found by itself in its mode, level 2 or better");
    }
    std::printf(fails ? "FAILED\n" : "OK\n");
    return fails ? 1 : 0;
}
