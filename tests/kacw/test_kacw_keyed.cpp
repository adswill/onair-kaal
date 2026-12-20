// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KACW keyed receiver: Morse and Ear round trips at a fixed SNR, speed found by itself, pitch found by ToneFinder.
#include "dect2/kacw/kacw.h"
#include "../common/test_util.h"
#include "kacw_util.h"
using namespace dect2::kacw;

static std::string run(const std::vector<cf>& x, const KeyedConfig& c, double* snr = nullptr, double* wpm = nullptr) {
    KeyedRx rx(c);
    for (size_t o = 0; o < x.size(); o += 1000) rx.push(x.data() + o, std::min<size_t>(1000, x.size() - o));
    if (snr) *snr = rx.snrDb();
    rx.flush();
    if (wpm) *wpm = rx.wpm();
    std::string t = rx.text();
    while (!t.empty() && t.back() == ' ') t.pop_back();
    return t;
}

int main() {
    const std::string msg = "CQ CQ DE LY1KA";
    KeyedConfig mc; mc.key = {20, 0}; mc.lowHz = 700;
    KeyedConfig ec; ec.ear = true; ec.key = {20, 0}; ec.lowHz = 600; ec.highHz = 800;
    // clean and at 6 dB (2.5 kHz): fixed seeds
    for (double snr : {40.0, 6.0}) {
        double got = 0;
        const std::string a = run(kacwtest::awgn(modulateMorse(msg, {{20, 0}, 700}), snr, 11), mc, &got);
        CHECK(a == msg, "morse at %.0f dB: '%s'", snr, a.c_str());
        if (snr == 6.0) CHECK(std::abs(got - snr) < 3.0, "morse snr estimate %.1f", got);
        const std::string b = run(kacwtest::awgn(modulateEar(msg, {{20, 0}, 600, 800}), snr, 12), ec, &got);
        CHECK(b == msg, "ear at %.0f dB: '%s'", snr, b.c_str());
        if (snr == 6.0) CHECK(std::abs(got - snr) < 3.0, "ear snr estimate %.1f", got);
    }
    // Ear close to the Morse limit: pitch decided by comparing the two tone energies, not by the on/off threshold
    for (unsigned seed : {21u, 22u, 23u}) {
        const std::string b = run(kacwtest::awgn(modulateEar(msg, {{20, 0}, 600, 800}), 4, seed), ec);
        CHECK(b == msg, "ear at 4 dB seed %u: '%s'", seed, b.c_str());
    }
    // speed found by itself: sent at 25 WPM, first guess 20
    {
        double w = 0;
        KeyedConfig a = mc; a.autoSpeed = true;
        const std::string r = run(kacwtest::awgn(modulateMorse(msg, {{25, 0}, 700}), 20, 3), a, nullptr, &w);
        CHECK(r == msg, "morse auto speed '%s'", r.c_str());
        CHECK(std::abs(w - 25) < 2.5, "wpm found %.1f", w);
        KeyedConfig e = ec; e.autoSpeed = true;
        const std::string q = run(kacwtest::awgn(modulateEar(msg, {{15, 0}, 600, 800}), 20, 4), e, nullptr, &w);
        CHECK(q == msg, "ear auto speed '%s'", q.c_str());
    }
    // noise alone gives nothing
    {
        std::vector<cf> z(48000 * 6, cf(0, 0));
        const std::string r = run(kacwtest::awgn(z, 0, 5), mc);
        CHECK(r.empty(), "noise decoded as '%s'", r.c_str());
    }
    // take() hands out only the new text
    {
        KeyedRx rx(mc);
        const auto x = kacwtest::awgn(modulateMorse("CQ DE LY1KA", {{20, 0}, 700}), 30, 6);
        rx.push(x.data(), x.size() / 2);
        const std::string t1 = rx.take();
        rx.push(x.data() + x.size() / 2, x.size() - x.size() / 2);
        rx.flush();
        std::string all = t1 + rx.take();
        while (!all.empty() && all.back() == ' ') all.pop_back();
        CHECK(all == "CQ DE LY1KA", "take pieces '%s'", all.c_str());
    }
    // ToneFinder: the two Ear pitches, in noise
    {
        ToneFinder tf;
        const auto x = kacwtest::awgn(modulateEar("CQ CQ DE LY1KA CQ CQ", {{20, 0}, 1234, 1434}), 10, 7);
        tf.push(x.data(), x.size());
        const auto pk = tf.peaks(2);
        CHECK(pk.size() == 2 && pk[0].db > 10, "peaks");
        if (pk.size() == 2) {
            const double lo = std::min(pk[0].hz, pk[1].hz), hi = std::max(pk[0].hz, pk[1].hz);
            CHECK(std::abs(lo - 1234) < 8 && std::abs(hi - 1434) < 8, "peaks at %.1f and %.1f", lo, hi);
        }
    }
    return testSummary("kacw_keyed");
}
