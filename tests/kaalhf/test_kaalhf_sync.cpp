// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KAAL-HF front end: V detection in noise (timing, offset), no false starts on noise or KAAL-M, speed from the buzz, crackle tracking.
#include "dect2/kaalhf/kaalhf.h"
#include "dect2/kaalm/generator.h"
#include "hf_test_channel.h"
#include <cmath>
#include <cstdio>
#include <random>

using namespace dect2::kaalhf;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL: " __VA_ARGS__); std::printf("\n"); fails++; } } while (0)

static std::vector<uint8_t> bytes(size_t n, std::mt19937& r) {
    std::vector<uint8_t> v(n);
    for (auto& b : v) b = (uint8_t)r();
    return v;
}

int main() {
    std::mt19937 rng(12345);
    KaalHfSync sync;

    // 1. V detection at -12 dB (2500 Hz), offsets within +-100 Hz
    {
        int ok = 0, det = 0;
        double worstT = 0, worstF = 0, eS = 0, eT = 0;
        for (int t = 0; t < 50; t++) {
            const Speed s = (Speed)(t % 4);
            const auto air = KaalHfModulator(s).modulate(bytes(40, rng));
            const size_t lead = 4800 + rng() % 19200;
            const double off = std::uniform_real_distribution<double>(-100, 100)(rng);
            const auto y = khf_test::channel(air, lead, 4800, off, -12, khf_test::bodyPower(air), rng);
            const auto x = decimateFromAir(y.data(), y.size());
            const auto v = sync.findStart(x);
            if (!v) continue;
            det++;
            const double te = std::fabs(v->startSample - lead / 10.0) / kFs * 1e3, fe = std::fabs(v->offsetHz - off);
            eS += std::pow(v->sweepOffsetHz - off, 2); eT += std::pow(v->offsetHz - off, 2);
            worstT = std::max(worstT, te); worstF = std::max(worstF, fe);
            if (te <= 0.2 && fe <= 2.0) ok++;
        }
        std::printf("V at -12 dB: %d/50 detected, %d/50 within 0.2 ms and 2 Hz (worst %.3f ms, %.2f Hz; rms offset error sweeps %.2f Hz, final %.2f Hz)\n",
                    det, ok, worstT, worstF, std::sqrt(eS / std::max(1, det)), std::sqrt(eT / std::max(1, det)));
        CHECK(ok >= 48, "V detection %d/50", ok);
    }

    // 2. 60 s of noise alone
    {
        std::vector<cf> air(48000 * 60, cf(0, 0));
        const auto y = khf_test::channel(air, 0, 0, 0, 0, 1.0, rng);
        const auto x = decimateFromAir(y.data(), y.size());
        const auto v = sync.findStart(x);
        std::printf("noise 60 s: %s\n", v ? "FALSE START" : "no start");
        CHECK(!v, "false start on noise at %.0f (score %.1f)", v ? v->startSample : 0, v ? v->score() : 0);
    }

    // 3. a KAAL-M signal in the same band (2.7 kHz SSB voice profile), clean and with noise
    {
        dect2::kaalm::Generator g;
        g.setProfile(dect2::kaalm::ProfileId::Audio1x8);
        dect2::kaalm::SlotInput in;
        in.pcm.resize(48000 * 20);
        for (size_t i = 0; i < in.pcm.size(); i++) in.pcm[i] = 0.3f * (float)std::sin(2 * 3.14159265 * 440 * i / 48000.0);
        in.channels = 1; in.name = "Test"; in.callsign = "TEST1";
        g.setSlot(0, in);
        auto bb = g.renderBaseband();
        const double fc = g.centerHz();
        for (size_t i = 0; i < bb.size(); i++) {
            const double ph = 2 * 3.14159265358979 * fc * (double)i / 48000.0;
            bb[i] *= cf((float)std::cos(ph), (float)std::sin(ph));
        }
        double p = 0;
        for (const cf& v : bb) p += std::norm(v);
        p /= bb.size();
        for (double snr : {40.0, 6.0}) {
            const auto y = khf_test::channel(bb, 0, 0, 0, snr, p, rng);
            const auto x = decimateFromAir(y.data(), y.size());
            const auto v = sync.findStart(x);
            std::printf("KAAL-M %.1f s at %+.0f dB: %s\n", bb.size() / 48000.0, snr, v ? "FALSE START" : "no start");
            CHECK(!v, "false start on KAAL-M at %.0f dB (score %.1f)", snr, v ? v->score() : 0);
        }
    }

    // 4. speed from the buzz at each speed's target SNR
    {
        const double snr[4] = {-12, -3, 8, 18};
        for (int si = 0; si < 4; si++) {
            int ok = 0, tries = 12;
            float worstMargin = 1e9f;
            for (int t = 0; t < tries; t++) {
                const Speed s = (Speed)si;
                const auto air = KaalHfModulator(s).modulate(bytes(si == 0 ? 60 : si == 1 ? 120 : 2000, rng));
                const double off = std::uniform_real_distribution<double>(-100, 100)(rng);
                const auto y = khf_test::channel(air, 9600, 0, off, snr[si], khf_test::bodyPower(air), rng);
                const auto x = decimateFromAir(y.data(), y.size());
                const auto v = sync.findStart(x);
                if (!v) continue;
                float sc[4];
                if (sync.identifySpeed(x, *v, sc) == s) ok++;
                float other = -1;
                for (int j = 0; j < 4; j++) if (j != si) other = std::max(other, sc[j]);
                worstMargin = std::min(worstMargin, sc[si] - other);
            }
            std::printf("speed %s at %+.0f dB: %d/%d identified (worst margin %.4f)\n", params((Speed)si).name, snr[si], ok, tries, worstMargin);
            CHECK(ok == tries, "speed %d identified %d/%d", si, ok, tries);
        }
    }

    // 5. crackles: a 50 ppm slow clock at +8 dB; the tracker finds the crackles and the drift
    {
        const auto air = KaalHfModulator(Speed::Normal).modulate(bytes(3000, rng));
        const double ratio = 1.0 + 50e-6;
        std::vector<cf> slow((size_t)(air.size() * ratio) - 2);
        for (size_t i = 0; i < slow.size(); i++) {
            const double t = i / ratio;
            const size_t k = (size_t)t;
            const float f = (float)(t - k);
            slow[i] = (1 - f) * air[k] + f * air[k + 1];
        }
        const auto y = khf_test::channel(slow, 4800, 4800, 37.0, 8, khf_test::bodyPower(air), rng);
        const auto x = decimateFromAir(y.data(), y.size());
        const auto v = sync.findStart(x);
        CHECK(v.has_value(), "no V for the crackle test");
        if (v) {
            CrackleTracker tr(Speed::Normal, *v);
            const auto res = tr.run(x);
            int found = 0;
            for (const auto& r : res) found += r.found;
            std::printf("crackles: %d/%zu found, drift %.1f ppm (true 50), offset %.2f samples\n", found, res.size(), tr.driftPpm(), tr.offsetSamples());
            CHECK(found >= (int)res.size() * 9 / 10 && res.size() > 20, "crackles found %d/%zu", found, res.size());
            CHECK(std::fabs(tr.driftPpm() - 50) < 15, "drift %.1f ppm", tr.driftPpm());
        }
    }

    std::printf(fails ? "FAILED (%d)\n" : "all passed\n", fails);
    return fails ? 1 : 0;
}
