// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// KAHY-TV in the Listen page's receiver: the sender's test picture -> AutoReceiver. Automatic mode shows no KAHY-TV pictures; the mode KAHY-TV
// (15) finds the signal by itself (no setting of its rate or tune) and fills the KAVL-style view.
#include "auto_rx.h"
#include "kahy_tx.h"

#include <chrono>
#include <cstdio>
#include <thread>

using namespace kaalapp;
static int fails = 0;
#define CHECK(c, m) do { if (!(c)) { std::printf("FAIL: %s\n", m); fails++; } } while (0)

int main() {
    for (int pass = 0; pass < 2; pass++) {   // pass 0: automatic mode; pass 1: KAHY-TV
        KahyTx::Settings s;
        KahyTx tx(s);
        if (!tx.start()) { std::printf("FAIL: sender: %s\n", tx.message().c_str()); return 1; }
        AutoReceiver rx;
        rx.configure(KahyTx::kRate);
        rx.setSilent(true);
        rx.setMode(pass == 0 ? 0 : 15);
        std::vector<std::complex<float>> buf(25600);
        int rev = 0, w = 0, h = 0;
        std::string name;
        const auto t0 = std::chrono::steady_clock::now();
        while (std::chrono::steady_clock::now() - t0 < std::chrono::seconds(pass == 0 ? 6 : 30) && !(pass == 1 && rev >= 5)) {
            const size_t n = tx.read(buf.data(), buf.size());
            if (!n) { std::this_thread::sleep_for(std::chrono::milliseconds(20)); continue; }
            rx.feed(buf.data(), n);
            const auto v = rx.viewShared();
            if (v) { rev = v->kavl.pictureRev; w = v->kavl.w; h = v->kavl.h; name = v->stationName; }
        }
        tx.stop();
        std::printf("pass %d: pictures %d (%dx%d), station '%s'\n", pass, rev, w, h, name.c_str());
        if (pass == 0) CHECK(rev == 0, "no KAHY-TV pictures in automatic mode");
        else CHECK(rev >= 5 && w == 640 && h == 360 && name == "KAHY-TV", "KAHY-TV found by itself in its mode");
    }
    std::printf(fails ? "FAILED\n" : "OK\n");
    return fails ? 1 : 0;
}
