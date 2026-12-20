// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KACW bench: SNR (peak tone power against noise in 2.5 kHz) at 1 % character errors, for plain Morse, Ear and Machine at one WPM,
// in white noise and in two-path fading (1 Hz Doppler), and the width holding 99 % of the power.
//   kacw_bench [wpm] [trials] [quick]
#include "dect2/kacw/kacw.h"
#include "kacw_util.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
using namespace dect2::kacw;

static const std::string kMsg = "CQ CQ DE LY1KA";
enum { M_MORSE, M_EAR, M_MACHINE };

static std::vector<cf> tx(int mode, double wpm) {
    if (mode == M_MORSE) return modulateMorse(kMsg, {{wpm, 0}, 700});
    if (mode == M_EAR) return modulateEar(kMsg, {{wpm, 0}, 600, 800});
    MachineParams p; p.wpm = wpm; p.baseHz = 900;
    return modulateMachine("LY1KA", kMsg, p);
}

static double errRate(int mode, double wpm, double snr, bool fading, int trials, unsigned seed0) {
    const std::vector<cf> clean = tx(mode, wpm);
    size_t err = 0, tot = 0;
    for (int t = 0; t < trials; t++) {
        const unsigned seed = seed0 + 977u * t;
        std::vector<cf> x = fading ? kacwtest::fade(clean, 1.0, seed) : clean;
        x = kacwtest::awgn(x, snr, seed + 1);
        std::string got;
        if (mode == M_MACHINE) {
            MachineParams p; p.wpm = wpm;
            MachineRx rx(p);
            for (size_t o = 0; o < x.size(); o += 4800) rx.push(x.data() + o, std::min<size_t>(4800, x.size() - o));
            const auto fr = rx.take();
            if (!fr.empty()) got = fr[0].text;
        } else {
            KeyedConfig c; c.ear = mode == M_EAR; c.key = {wpm, 0}; c.lowHz = mode == M_EAR ? 600 : 700; c.highHz = 800;
            KeyedRx rx(c);
            for (size_t o = 0; o < x.size(); o += 4800) rx.push(x.data() + o, std::min<size_t>(4800, x.size() - o));
            rx.flush();
            got = rx.text();
            while (!got.empty() && got.back() == ' ') got.pop_back();
        }
        err += std::min(editDistance(got, kMsg), kMsg.size());
        tot += kMsg.size();
    }
    return (double)err / tot;
}

// the lowest SNR at which the error rate is 1 % or less, interpolated; scanning down in 1 dB steps from hi until it fails twice
static double snrAt1(int mode, double wpm, bool fading, int trials, double hi, double lo, double step) {
    double prevS = hi, prevE = 1;
    bool have = false;
    int fails = 0;
    double found = 99;
    for (double s = hi; s >= lo; s -= step) {
        const double e = errRate(mode, wpm, s, fading, trials, 1000 + (unsigned)(s * 10 + 500));
        if (e <= 0.01) { found = s; have = true; fails = 0; }
        else if (have && ++fails >= 2) break;
        else if (!have && e > 0.5 && s < hi - 12) break;
        prevS = s; prevE = e;
    }
    (void)prevS; (void)prevE;
    return have ? found : 99;
}

// character error rate against SNR, in white noise and in fading (Morse and Ear; Machine counts the whole frame as right or wrong)
static void curve(double wpm, int trials, int only) {
    printf("Character error rate (%%), %.0f WPM, \"%s\", %d trials a point\n", wpm, kMsg.c_str(), trials);
    printf("%-8s %-7s", "mode", "channel");
    for (double s = 18; s >= -12; s -= 3) printf(" %6.0f", s);
    printf("   (SNR dB)\n");
    const char* names[3] = {"Morse", "Ear", "Machine"};
    for (int m = 0; m < 3; m++) {
        if (only >= 0 && m != only) continue;
        for (int f = 0; f < 2; f++) {
            printf("%-8s %-7s", names[m], f ? "fading" : "white");
            for (double s = 18; s >= -12; s -= 3) printf(" %6.1f", 100 * errRate(m, wpm, s, f == 1, trials, 5000 + (unsigned)(s * 10 + 500)));
            printf("\n");
        }
    }
}

int main(int argc, char** argv) {
    const double wpm = argc > 1 ? atof(argv[1]) : 20;
    const int trials = argc > 2 ? atoi(argv[2]) : 12;
    const bool quick = argc > 3 && !strcmp(argv[3], "quick");
    if (argc > 3 && !strcmp(argv[3], "curve")) { curve(wpm, trials, argc > 4 ? atoi(argv[4]) : -1); return 0; }
    const char* names[3] = {"Morse", "Ear", "Machine"};
    const double step = quick ? 2 : 1;
    double res[3][2], width[3];
    for (int m = 0; m < 3; m++) {
        width[m] = occupiedHz(tx(m, wpm));
        for (int f = 0; f < 2; f++) res[m][f] = snrAt1(m, wpm, f == 1, trials, f ? 24 : 14, -24, step);
    }
    printf("KACW at %.0f WPM, \"%s\", %d trials a point (SNR: peak tone power vs noise in 2.5 kHz; 99 dB = never reached)\n", wpm, kMsg.c_str(), trials);
    printf("%-8s %12s %12s %10s %10s\n", "mode", "AWGN dB@1%", "fading dB@1%", "width Hz", "seconds");
    for (int m = 0; m < 3; m++) {
        const double sec = m == M_MORSE ? morseSeconds(kMsg, {wpm, 0}) : m == M_EAR ? earSeconds(kMsg, {wpm, 0}) : [&] { MachineParams p; p.wpm = wpm; return machineSeconds(kMsg, p); }();
        printf("%-8s %12.1f %12.1f %10.0f %10.1f\n", names[m], res[m][0], res[m][1], width[m], sec);
    }
    if (quick) {
        // sanity for the slow test: Machine hears below Morse in white noise, Ear is as good as Morse within a few dB
        const bool ok = res[2][0] < res[0][0] - 3 && res[1][0] < res[0][0] + 20 && res[2][0] < 90;
        printf(ok ? "sweep ok\n" : "sweep FAILED\n");
        return ok ? 0 : 1;
    }
    return 0;
}
