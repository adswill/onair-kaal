// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KAAL-M sender peaks and shoulders (1.9): the generator's signal has lower peaks (active constellation extension, QPSK / 16-QAM clipped
// 1 dB harder) and lower shoulders (overlapped symbol joins) than 1.8 sent, and today's receiver, which is 1.8's, still decodes every
// superframe. Limits from tests/kaalm/kaalm_papr_bench.cpp (1.8 -> 1.9): PAPR at 99.9 % 7.64 -> 6.76 dB (72 kbit/s strong),
// 7.65 -> 5.74 dB (32 kbit/s weak); worst shoulder 3..6 % outside the band 35.7 -> 43.4 and 35.6 -> 43.1 dBc.
#include "dect2/kaalm/generator.h"
#include "dect2/kaalm/receiver.h"
#include "hf_channel.h"
#include <algorithm>
#include <cmath>
#include <cstdio>

using namespace dect2::kaalm;

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

// 99.9 % point of the envelope power CCDF against the mean (dB)
static double papr999(const std::vector<cf>& z) {
    std::vector<float> p(z.size());
    double e = 0;
    for (size_t i = 0; i < z.size(); i++) { p[i] = std::norm(z[i]); e += p[i]; }
    const size_t q = (size_t)(0.999 * p.size());
    std::nth_element(p.begin(), p.begin() + q, p.end());
    return 10 * std::log10(p[q] / (e / p.size()));
}

// worst side: mean PSD 3..6 % of the width (at least 4..8 carrier spacings) outside each edge against the mean in-band PSD (dBc)
static double shoulderDbc(const std::vector<cf>& z, const OfdmLayout& L) {
    const int N = L.cfg().fftSize, K = L.cfg().numCarriers, Lw = 2 * N;   // bin = half a carrier spacing
    std::vector<double> psd(Lw, 0);
    std::vector<cf> a(Lw);
    for (size_t st = 0; st + Lw <= z.size(); st += Lw / 2) {
        for (int i = 0; i < Lw; i++) a[i] = z[st + i] * (float)(0.5 - 0.5 * std::cos(2 * M_PI * (i + 0.5) / Lw));
        fft(a, false);
        for (int i = 0; i < Lw; i++) psd[i] += std::norm(a[i]);
    }
    const double c0 = L.firstBin() + (K - 1) / 2.0;   // centre, in carrier spacings
    // the lower shoulder of a signal this close to 0 Hz reaches below it: only bins inside the spectrum count (reading before its start gave
    // whatever lay in memory there, 34 dBc on Linux, 43 on macOS, now and then a crash)
    auto idx = [&](double c) { return (long)std::lround((c0 + c) * 2); };
    auto at = [&](double c) { return psd[(size_t)idx(c)]; };
    double inb = 0; int ni = 0;
    for (double c = -K / 2.0 + 2; c <= K / 2.0 - 3; c += 0.5) { inb += at(c); ni++; }
    inb /= ni;
    const double a0 = std::max(4.0, 0.03 * K), a1 = std::max(8.0, 0.06 * K);
    double up = 0, lo = 0; int nu = 0, nl = 0;
    for (double c = a0; c <= a1; c += 0.5) {
        up += at(K / 2.0 - 0.5 + c); nu++;
        if (idx(-K / 2.0 - 0.5 - c) >= 0) { lo += at(-K / 2.0 - 0.5 - c); nl++; }
    }
    return 10 * std::log10(inb / std::max(up / nu, nl ? lo / nl : 0.0));
}

int main() {
    struct Case { ProfileId id; double maxPapr, minShoulder; };
    const Case cases[] = {
        {widthProfileId(1, 0, SignalVariant::Strong), 7.2, 40},   // 64-QAM: extension only
        {widthProfileId(1, 1, SignalVariant::Weak), 6.6, 40},     // 16-QAM: extension and the 5.5 dB clip
    };
    for (const Case& cs : cases) {
        const BroadcastProfile& p = profileById(cs.id);
        Generator g;
        g.setProfile(cs.id);
        SlotInput in;
        in.channels = p.stereo ? 2 : 1;
        const size_t n = (size_t)(p.superframeSeconds() * 3 * 48000);
        in.pcm.resize(n * in.channels);
        for (size_t i = 0; i < n; i++)
            for (int c = 0; c < in.channels; c++) in.pcm[i * in.channels + c] = (float)(0.2 * std::sin(2 * M_PI * 330 * i / 48000.0) + 0.05 * std::sin(2 * M_PI * 1234.5 * i / 48000.0));
        in.name = "S"; in.callsign = "ABC123";
        for (int s = 0; s < p.slots; s++) g.setSlot(s, in);
        const std::vector<float> tx = g.render();
        const OfdmConfig oc = ofdmConfigFor(p);
        const OfdmLayout L(oc);
        const int frames = (int)(tx.size() / L.frameSamples());
        const std::vector<cf> z = analyticSignal(tx.data(), tx.size());
        const double pp = papr999(z), sh = shoulderDbc(z, L);
        printf("%s: PAPR(99.9 %%) %.2f dB (max %.2f), shoulder %.1f dBc (min %.0f)\n", p.name, pp, cs.maxPapr, sh, cs.minShoulder);
        CHECK(pp <= cs.maxPapr, "%s PAPR %.2f > %.2f", p.name, pp, cs.maxPapr);
        CHECK(sh >= cs.minShoulder, "%s shoulder %.1f < %.0f dBc", p.name, sh, cs.minShoulder);
        // today's receiver (1.8's) decodes every level of every superframe, in noise 1 dB over the bench threshold
        std::vector<float> x(4000 * (size_t)p.sampleRate / 48000, 0.f);
        x.insert(x.end(), tx.begin(), tx.end());
        x.insert(x.end(), (size_t)L.frameSamples(), 0.f);
        double e = 0;
        for (float v : tx) e += (double)v * v;
        kaalmtest::Rng rng(7);
        kaalmtest::Watterson w; w.fs = p.sampleRate; w.fading = false;
        const double snr = p.fullThresholdDb > 0 ? p.fullThresholdDb + 4.5 : 22;   // the bench found today's threshold at fullThresholdDb + 3.5
        const std::vector<float> y = kaalmtest::applyChannel(x, w, snr, L.bandwidthHz(), rng, e / (double)tx.size());
        KaalmReceiver rx(p.id);
        rx.selectSlot(0);
        for (size_t i = 0; i < y.size(); i += 4800) rx.feed(y.data() + i, std::min<size_t>(4800, y.size() - i));
        const int full = (int)rx.status().slots[0].levelOkCount[p.numLevels - 1];
        printf("  receiver at %.1f dB band SNR: %d of %d superframes decoded\n", snr, full, frames);
        CHECK(full >= frames, "%s decoded %d of %d", p.name, full, frames);
    }
    printf(fails ? "FAILED\n" : "OK\n");
    return fails ? 1 : 0;
}
