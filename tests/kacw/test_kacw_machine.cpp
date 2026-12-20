// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KACW Machine: frames round trip clean, at a low SNR, at odd pitches and starts, long text in several frames, nothing from noise.
#include "dect2/kacw/kacw.h"
#include "../common/test_util.h"
#include "kacw_util.h"
using namespace dect2::kacw;

static std::vector<MachineFrame> run(const std::vector<cf>& x, const MachineParams& p, int* locks = nullptr) {
    MachineRx rx(p);
    std::vector<MachineFrame> all;
    for (size_t o = 0; o < x.size(); o += 777) {
        rx.push(x.data() + o, std::min<size_t>(777, x.size() - o));
        for (auto& f : rx.take()) all.push_back(f);
    }
    if (locks) *locks = rx.locks();
    return all;
}

int main() {
    const MachineTiming t = machineTiming(20, 3);
    CHECK(std::abs(t.symbolSec - 0.02) < 1e-9 && std::abs(t.baud - 50) < 1e-6 && t.decim >= 6 && t.decim <= 12, "timing %d", t.decim);
    const std::string msg = "CQ CQ DE LY1KA";
    MachineParams p; p.wpm = 20;
    const auto sy = machineSymbols("LY1KA", msg);
    CHECK((int)sy.size() == kSyncSymbols + 58 + 6 * 16, "frame symbols %zu", sy.size());
    CHECK(std::abs(machineSeconds(msg, p) - sy.size() * 0.02) < 1e-9, "machineSeconds");
    {
        const auto y = modulateMachine("LY1KA", msg, p);
        float pk = 0; for (auto v : y) pk = std::max(pk, std::abs(v));
        CHECK(pk > 0.99f && pk < 1.001f, "peak");
        const double w = occupiedHz(y);
        CHECK(w > 150 && w < 450, "machine width %.0f Hz", w);
    }
    for (double snr : {40.0, -4.0}) {
        for (double base : {900.0, 1337.0, 2100.0}) {
            MachineParams q = p; q.baseHz = base;
            const auto x = kacwtest::awgn(modulateMachine("LY1KA", msg, q), snr, 21 + (unsigned)base, 1.37, 1.0);
            int locks = 0;
            const auto r = run(x, p, &locks);
            CHECK(r.size() == 1 && r[0].text == msg && r[0].callsign == "LY1KA", "snr %.0f base %.0f: %zu frames, locks %d, '%s'", snr, base, r.size(), locks, r.empty() ? "" : r[0].text.c_str());
            if (r.size() == 1) {
                CHECK(std::abs(r[0].baseHz - base) < 6, "base found %.1f for %.0f", r[0].baseHz, base);
                if (snr < 10) CHECK(std::abs(r[0].snrDb - snr) < 3.0, "snr estimate %.1f for %.0f", r[0].snrDb, snr);
            }
        }
    }
    // several frames: 200 characters
    {
        std::string long200;
        for (int i = 0; i < 200; i++) long200 += "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 "[i % 37];
        const auto x = kacwtest::awgn(modulateMachine("LY1KA", long200, p), 5, 31);
        const auto r = run(x, p);
        CHECK(r.size() == 2 && r[0].text.size() == 128 && r[1].text.size() == 72 && r[0].text + r[1].text == long200, "long: %zu frames", r.size());
    }
    // noise alone gives no frame
    {
        std::vector<cf> z(48000 * 20, cf(0, 0));
        const auto r = run(kacwtest::awgn(z, 0, 41), p);
        CHECK(r.empty(), "noise gave %zu frames", r.size());
    }
    // false syncs in noise: each costs a decode attempt
    {
        std::vector<cf> z(48000 * 60, cf(0, 0));
        int locks = 0;
        run(kacwtest::awgn(z, 0, 42), p, &locks);
        CHECK(locks <= 3, "false syncs: %d in 60 s", locks);
    }
    // a corrupted frame is refused, not shown
    {
        auto x = kacwtest::awgn(modulateMachine("LY1KA", msg, p), 30, 51);
        for (size_t i = 60000; i < 160000; i++) x[i] = cf(0, 0);   // wipe a stretch of the data
        const auto r = run(x, p);
        CHECK(r.empty(), "wiped frame decoded");
    }
    return testSummary("kacw_machine");
}
