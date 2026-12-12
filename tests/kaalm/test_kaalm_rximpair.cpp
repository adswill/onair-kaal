// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Two receiver impairments the channel estimate alone does not follow:
//  - oscillator phase noise: the phase of the whole symbol wanders at random from one symbol to the next (a cheap tuner's or transmitter's
//    oscillator, modelled as a Wiener phase with a Lorentzian line width). The estimate is smoothed over several symbols and only follows a
//    steady drift, so 16/64-QAM cells are rotated off their points.
//  - impulse noise (static crashes, switching spikes): short loud bursts that hit every carrier of one or two symbols.
// KAALM_RXIMPAIR_SWEEP=1 prints a table (superframes decoded of those sent) instead of checking.
#include "dect2/kaalm/generator.h"
#include "dect2/kaalm/receiver.h"
#include "dect2/kaalm/rxprof.h"
#include "hf_channel.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

using namespace dect2::kaalm;
static int g_fail = 0;
static int g_full = 0;   // superframes with every level decoded, of the last run()
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); g_fail++; } } while (0)

static std::vector<float> tone(double seconds, int ch, uint64_t seed) {
    const size_t n = (size_t)(seconds * 48000);
    std::vector<float> x(n * ch);
    kaalmtest::Rng rng(seed);
    double lp = 0;
    for (size_t i = 0; i < n; i++) {
        lp = 0.9 * lp + 0.1 * rng.gauss();
        const double v = 0.2 * std::sin(2 * M_PI * 330 * i / 48000.0) + 0.12 * lp;
        for (int c = 0; c < ch; c++) x[i * ch + c] = (float)v;
    }
    return x;
}

struct Impair {
    double linewidthHz = 0;   // phase noise: Lorentzian line width of the oscillator
    double crashesPerSec = 0; // impulse noise: bursts per second
    double crashDb = 20;      // burst power above the signal's
    double crashMs = 0.4;     // burst length
};

// superframes decoded (level 0) of sf sent
static int run(ProfileId id, double snrDb, const Impair& im, int sf, uint64_t seed) {
    Generator g;
    g.setProfile(id);
    const BroadcastProfile& p = g.profile();
    SlotInput in;
    in.channels = p.stereo ? 2 : 1;
    in.pcm = tone(p.superframeSeconds() * sf, in.channels, 7);
    in.name = "S"; in.callsign = "ABC123";
    g.setSlot(0, in);
    const std::vector<float> tx = g.render();
    const OfdmConfig oc = ofdmConfigFor(p);
    const OfdmLayout lay(oc);
    std::vector<float> x(4000 * (size_t)p.sampleRate / 48000, 0.f);
    x.insert(x.end(), tx.begin(), tx.end());
    x.insert(x.end(), (size_t)lay.frameSamples(), 0.f);
    kaalmtest::Rng rng(seed);
    if (im.linewidthHz > 0) {   // Wiener phase: variance 2 pi B per second
        const std::vector<cf> z = analyticSignal(x.data(), x.size());
        const double sd = std::sqrt(2 * M_PI * im.linewidthHz / p.sampleRate);
        double ph = 0;
        for (size_t i = 0; i < x.size(); i++) { ph += sd * rng.gauss(); x[i] = (z[i] * std::polar(1.0f, (float)ph)).real(); }
    }
    const double sig = (double)oc.outRms * oc.outRms;
    kaalmtest::Watterson w;
    w.fs = p.sampleRate; w.fading = false;
    if (const char* f = std::getenv("KAALM_RXIMPAIR_FADE")) {   // "doppler,delayMs": a two-path fading channel
        w.fading = true;
        std::sscanf(f, "%lf,%lf", &w.dopplerHz, &w.delayMs);
    }
    std::vector<float> y = kaalmtest::applyChannel(x, w, snrDb, lay.bandwidthHz(), rng, sig);
    if (im.crashesPerSec > 0) {
        const double amp = std::sqrt(sig * std::pow(10.0, im.crashDb / 10));
        const size_t len = (size_t)(im.crashMs * 1e-3 * p.sampleRate);
        const double meanGap = p.sampleRate / im.crashesPerSec;
        for (double at = meanGap * rng.uni(); at + (double)len < (double)y.size(); at += meanGap * (0.2 + 1.6 * rng.uni()))
            for (size_t i = 0; i < len; i++) y[(size_t)at + i] += (float)(amp * rng.gauss());
    }
    KaalmReceiver rx(p.id);
    rx.selectSlot(0);
    for (size_t i = 0; i < y.size(); i += 4800) rx.feed(y.data() + i, std::min<size_t>(4800, y.size() - i));
    if (std::getenv("KAALM_RXIMPAIR_DEBUG")) {
        const KaalmStatus& st = rx.status();
        printf("  [locked %d sf %llu lost %llu searches %llu relocks %llu snr %.1f cfo %.2f drift %.1f ctrl %d cw ok %llu bad %llu]\n", st.locked,
               (unsigned long long)st.superframes, (unsigned long long)st.lostSuperframes, (unsigned long long)st.searches, (unsigned long long)st.relocks,
               st.snrDb, st.cfoHz, st.driftPpm, st.slots[0].controlOk, (unsigned long long)st.slots[0].codewordsOk, (unsigned long long)st.slots[0].codewordsBad);
    }
    g_full = (int)rx.status().slots[0].superframesFull;
    return (int)rx.status().slots[0].levelOkCount[0];
}

int main() {
    const ProfileId strong72 = widthProfileId(1, 0, SignalVariant::Strong), strong32 = widthProfileId(1, 1, SignalVariant::Strong),
                    weak32 = widthProfileId(1, 1, SignalVariant::Weak), def = ProfileId::Layered2x24;
    if (const char* one = std::getenv("KAALM_RXIMPAIR_DEBUG")) {   // KAALM_RXIMPAIR_DEBUG=linewidth: one strong 32 kbit/s run at 25 dB
        Impair im; im.linewidthHz = std::atof(one);
        printf("%d of 8\n", run(strong32, 25, im, 8, 11));
        return 0;
    }
    if (std::getenv("KAALM_RXIMPAIR_FADESWEEP")) {   // with KAALM_RXIMPAIR_FADE set: decoded of 20 per SNR
        namespace rp = dect2::kaalm::rxprof;
        rp::enable(true);
        for (ProfileId id : {weak32, def, strong32}) {
            rp::reset();
            printf("%-26s:", profileById(id).name);
            std::string full;
            for (double snr : {6.0, 9.0, 12.0, 15.0, 18.0, 21.0, 24.0}) {
                printf("  %2.0f dB %2d", snr, run(id, snr, Impair{}, 20, 21));
                full += " " + std::to_string(g_full);
                fflush(stdout);
            }
            if (profileById(id).numLevels > 1) printf("   all levels:%s", full.c_str());
            const double ns = (double)rp::state().ns[rp::Demod] + (double)rp::state().ns[rp::Aided] + (double)rp::state().ns[rp::Llr] + (double)rp::state().ns[rp::Ldpc];
            printf("   decode %.1f ms/sf\n", ns / 1e6 / (7 * 20));
        }
        return 0;
    }
    if (std::getenv("KAALM_RXIMPAIR_SWEEP")) {
        const int sf = 12;
        for (ProfileId id : {strong72, strong32, weak32, def}) {
            const BroadcastProfile& p = profileById(id);
            for (double lw : {0.0, 0.1, 0.15, 0.2, 0.5, 1.0}) {
                printf("%-26s phase noise %4.2f Hz:", p.name, lw);
                for (double snr : {12.0, 15.0, 18.0, 21.0, 25.0}) { Impair im; im.linewidthHz = lw; printf("  %2.0f dB %2d", snr, run(id, snr, im, sf, 11)); }
                printf("   (of %d)\n", sf);
                fflush(stdout);
            }
            for (double cps : {2.0, 6.0, 15.0}) {
                if (std::string(std::getenv("KAALM_RXIMPAIR_SWEEP")) == "phase") break;
                printf("%-26s crashes %4.1f/s     :", p.name, cps);
                for (double snr : {12.0, 15.0, 18.0, 21.0, 25.0}) { Impair im; im.crashesPerSec = cps; printf("  %2.0f dB %2d", snr, run(id, snr, im, sf, 13)); }
                printf("   (of %d)\n", sf);
                fflush(stdout);
            }
        }
        return 0;
    }
    {   // clean: unchanged
        const int n = run(strong32, 25, Impair{}, 6, 11);
        CHECK(n >= 6, "clean 32 kbit/s strong at 25 dB: %d of 6", n);
    }
    {   // static crashes 20 dB over the signal, 6 a second: no superframe decoded before blanking
        Impair im; im.crashesPerSec = 6;
        const int a = run(strong32, 21, im, 6, 13), b = run(def, 15, im, 6, 13);
        CHECK(a >= 5, "32 kbit/s strong, 6 crashes/s at 21 dB: %d of 6", a);
        CHECK(b >= 5, "2x24, 6 crashes/s at 15 dB: %d of 6", b);
    }
    {   // oscillator phase noise: the common turn of each symbol is taken out
        Impair a; a.linewidthHz = 0.1;
        Impair b; b.linewidthHz = 0.5;
        const int n1 = run(strong32, 25, a, 6, 11), n2 = run(weak32, 15, b, 6, 11);
        CHECK(n1 >= 5, "32 kbit/s strong, 0.1 Hz phase noise at 25 dB: %d of 6", n1);
        CHECK(n2 >= 5, "32 kbit/s weak, 0.5 Hz phase noise at 15 dB: %d of 6", n2);
    }
    printf("%s\n", g_fail ? "FAILED" : "all passed");
    return g_fail ? 1 : 0;
}
