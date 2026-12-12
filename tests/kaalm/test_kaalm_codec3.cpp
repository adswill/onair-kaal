// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The 1.8 codec (KAVA version 3) on the air: stereo services of 128, 192 and 256 kbit/s announce it in the control block, the receiver follows, and wide stereo
// comes back with M and S about equally noisy (version 2 left S several dB noisier). A mono service of such a station and the lower rates stay version 2.
#include "dect2/kaalm/generator.h"
#include "dect2/kaalm/kaalm_decoder.h"
#include <cmath>
#include <cstdio>

using namespace dect2;
static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); g_fail++; } } while (0)

int main() {
    const int SF = 4;
    const size_t n = (size_t)(1.3 * SF * 48000) + 48000;
    // wide stereo with a noise floor: different tones left and right, independent noise
    kaalm::SlotInput in;
    in.channels = 2; in.name = "Wide"; in.callsign = "WIDE";
    in.pcm.resize(n * 2);
    unsigned r = 7;
    for (size_t i = 0; i < n; i++) {
        const double t = i / 48000.0;
        for (int c = 0; c < 2; c++) {
            r = r * 1664525u + 1013904223u;
            in.pcm[2 * i + c] = (float)(0.2 * std::sin(2 * M_PI * (c ? 2210 : 1340) * t) + 0.15 * std::sin(2 * M_PI * 220 * t) + ((r >> 8) / 8388608.0 - 1.0) * 0.04);
        }
    }
    const int rates[4] = {kaalm::kRate128, kaalm::kRate192, kaalm::kRate256, 1};   // the last: 32 kbit/s, which stays version 2
    for (int ri : rates) {
        const kaalm::ProfileId id = kaalm::widthProfileId(1, ri, kaalm::SignalVariant::Strong);
        kaalm::Generator g;
        g.setProfile(id);
        g.setSlot(0, in);
        std::vector<kaalm::cf> bb = g.renderBaseband();
        const double rate = g.profile().sampleRate;
        bb.insert(bb.end(), (size_t)rate * 2, kaalm::cf(0, 0));
        // the flag in the control block
        kaalm::ControlBlock cb;
        const auto lv = g.slotLevelBytes(0, 0);
        const bool parsed = !lv.empty() && lv[0].size() >= 16 && kaalm::ControlBlock::unpack(lv[0].data(), cb);
        const bool want3 = ri != 1;
        CHECK(parsed && ((cb.audioChannels & kaalm::kCodec3Flag) != 0) == want3 && (cb.audioChannels & kaalm::kNewCodecFlag) && (cb.audioChannels & ~kaalm::kChannelFlags) == 2,
              "%d kbit/s: control block channels byte 0x%02x", kaalm::kWidthRates[ri], parsed ? cb.audioChannels : 0);
        KaalmDecoder d(id);
        d.configure(rate);
        for (size_t pos = 0; pos < bb.size(); pos += 7001) d.feed(bb.data() + pos, std::min<size_t>(7001, bb.size() - pos));
        KaalDecoderStatus st;
        d.status(st);
        printf("%d kbit/s: frames ok %llu, %s\n", kaalm::kWidthRates[ri], (unsigned long long)st.framesOk, st.summary.c_str());
        const std::vector<float> a = d.takeAudio();
        CHECK(d.audioChannels() == 2 && a.size() >= (size_t)(SF - 2) * 62400 * 2, "%d kbit/s: audio %zu samples, %d ch", kaalm::kWidthRates[ri], a.size(), d.audioChannels());
        if (a.size() < 96000 * 2) continue;
        // align on the left channel, then the noise of M and S over two seconds
        const size_t span = 48000, from = 24000;
        long bestLag = 0; double bc = -1;
        for (long lag = -1920 * 12; lag <= 1920 * 80; lag += 1920) {   // whole 40 ms groups: the receiver may start one superframe late
            double c = 0;
            if ((long)from + lag < 0 || (size_t)((long)from + lag) + span >= n) continue;
            for (size_t i = from; i < from + 4800; i++) c += (double)a[2 * i] * in.pcm[2 * (size_t)((long)i + lag)];
            if (c > bc) { bc = c; bestLag = lag; }
        }
        double nm = 0, ns = 0, sig = 0;
        for (size_t i = from; i < from + span && 2 * i + 1 < a.size(); i++) {
            const size_t j = (size_t)((long)i + bestLag);
            const double dl = a[2 * i] - in.pcm[2 * j], dr = a[2 * i + 1] - in.pcm[2 * j + 1];
            nm += (dl + dr) * (dl + dr); ns += (dl - dr) * (dl - dr);
            sig += (double)in.pcm[2 * j] * in.pcm[2 * j] + (double)in.pcm[2 * j + 1] * in.pcm[2 * j + 1];
        }
        const double snr = 10 * std::log10(sig / (0.5 * (nm + ns) + 1e-20)), sOverM = 10 * std::log10((ns + 1e-20) / (nm + 1e-20));
        printf("%d kbit/s: %.1f dB, S noise %+.1f dB over M (lag %ld)\n", kaalm::kWidthRates[ri], snr, sOverM, bestLag);
        if (want3) CHECK(std::fabs(sOverM) < 2.5 && snr > 18, "%d kbit/s: version 3 not in use (%.1f dB, S %+.1f dB over M)", kaalm::kWidthRates[ri], snr, sOverM);
    }
    if (g_fail) { printf("FAILED (%d)\n", g_fail); return 1; }
    printf("OK\n");
    return 0;
}
