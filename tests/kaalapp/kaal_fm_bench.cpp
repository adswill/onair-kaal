// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// Developer tool: what the KAAL-FM transmitter's generator costs, stage by stage, on one thread (the way produceFm makes it).
//   kaal_fm_bench [SECONDS=60] [LINK_RATE_HZ=0 (0: the 456 kHz output as it is)]
// Three looping music-like sources: A as FM stereo + RDS, C and D as the two KAAL-M blocks (kKaalFmSideProfile), in segments of 12
// superframes. Printed: milliseconds of work per second of signal for each stage, and the total as a fraction of real time (cpuLoad()).
// The FM part and the sidebands are timed with two modulators on the same input (one without sidebands), so "sidebands" is the difference.
// Built with -DKAAL_FM_BENCH_NO_KAVA (only kaal_fm.cpp and this file, e.g. for x86-64 under Rosetta, where there is no KAVA library), the
// blocks are complex noise at the KAAL-M level instead of Generator output (their rows read 0), and there is no resampling.
#include "kaal_fm.h"
#ifndef KAAL_FM_BENCH_NO_KAVA
#include "dect2/dsp/resampler.h"
#include "dect2/kaalm/generator.h"
#include "kaalm_tx.h"
#include "music4_feed.h"
#endif
#include <random>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace kaalapp;
using Clock = std::chrono::steady_clock;

namespace {
struct Music {   // filtered noise with two tones per channel, looping forever
    uint32_t s;
    double lp[2] = {0, 0};
    uint64_t n = 0;
    void read(float* x, size_t frames) {
        for (size_t i = 0; i < frames; i++, n++)
            for (int c = 0; c < 2; c++) {
                s = s * 1664525u + 1013904223u;
                lp[c] = 0.9 * lp[c] + 0.1 * ((double)(s >> 8) / 8388608.0 - 1.0);
                x[i * 2 + c] = (float)(1.5 * lp[c] + 0.2 * std::sin(2 * M_PI * (440.0 + 110 * c) * (double)n / 48000.0) + 0.1 * std::sin(2 * M_PI * 3000.0 * (double)n / 48000.0));
            }
    }
};
double since(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }
}  // namespace

int main(int argc, char** argv) {
    const double secs = argc > 1 ? atof(argv[1]) : 60;
    const double link = argc > 2 ? atof(argv[2]) : 0;
#ifndef KAAL_FM_BENCH_NO_KAVA
    const auto pid = (dect2::kaalm::ProfileId)kKaalFmSideProfile;
    const dect2::kaalm::BroadcastProfile& sp = kaalapp::kaalmSignal(pid, false, 0);   // as produceFm: the new signal's own row
    const int sideKava = dect2::kaalm::kHasMusic4 && dect2::kaalm::music4PacketsPerSuperframe(sp, kKaalFmSideKbps) ? kKaalFmSideKbps : 0;
    std::unique_ptr<kaalapp::Music4Feed> feed[2];
    const size_t frames = (size_t)std::llround(sp.superframeSeconds() * 48000) * 12;
#else
    const size_t frames = 48000 * 12 * 12 / 10;   // 12 superframes of 1.2 s
    std::mt19937 rng(5);
    std::normal_distribution<float> nd(0, 0.2f);
#endif
    Music src[3] = {{1}, {2}, {3}};
    KaalFmModulator fmOnly(50, 0), fmAll(50, kKaalFmSideC | kKaalFmSideD);
#ifndef KAAL_FM_BENCH_NO_KAVA
    dect2::RationalResampler rs;
    const bool resample = link > 0 && link != (double)kKaalFmRate;
    if (resample && !rs.configure((double)kKaalFmRate, link)) { fprintf(stderr, "no resampler for %.0f Hz\n", link); return 2; }
#else
    const bool resample = false;   // (the resampler is core code: left out of this build)
    (void)link;
#endif
    double tGen[2] = {0, 0}, tFm = 0, tAll = 0, tRs = 0, tConv = 0;
    KaalFmModulator::Timing st;
    std::vector<float> pcm[3];
    std::vector<dect2::cf32> side[2], iq, iq2, out;
    uint64_t sf = 0;
    double done = 0;
    for (; done < secs; done += (double)frames / 48000) {
        for (int i = 0; i < 3; i++) { pcm[i].resize(frames * 2); src[i].read(pcm[i].data(), frames); }
        for (int k = 0; k < 2; k++) {
            const auto t0 = Clock::now();
#ifdef KAAL_FM_BENCH_NO_KAVA
            if (k < 0) continue;
            for (size_t i = 0; i < frames; i++) side[k].emplace_back(nd(rng), nd(rng));
            continue;
#else
            dect2::kaalm::Generator g;
            if (sp.level != dect2::kaalm::ProtectionLevel::Standard) g.setProfile(pid, sp.level); else g.setProfile(pid, sp.family);
            if (!sideKava) g.setSimpleCodec(true);
            dect2::kaalm::SlotInput in;
            in.channels = 2;
            in.name = k ? "Bench D" : "Bench C";
            in.callsign = "BENCH";
            in.pcm = pcm[k + 1];
            in.kbps = sideKava;
            if (sideKava) {   // the KAVA 16 kbit/s sound, encoded by the feed's own thread
                if (!feed[k]) feed[k] = std::make_unique<kaalapp::Music4Feed>(sideKava, [] {}, nullptr, false);
                feed[k]->push(in.pcm);
                std::vector<uint8_t> unusedBackup;
                for (size_t n = frames / dect2::kaalm::kMusic4Frames; n > 0; n--) feed[k]->take(in.music4, unusedBackup, [] { return false; }, [] { return false; });
            }
            g.setSlot(0, in);
            dect2::kaalm::StationMetadata m;
            m.stationName = in.name;
            g.setMetadata(m);
            g.setSlotMetadata(0, m);
            g.setCarouselPosition(sf);
            const std::vector<dect2::cf32> bb = g.renderBaseband();
            side[k].insert(side[k].end(), bb.begin(), bb.end());
            if (side[k].size() < frames) side[k].resize(frames);
            tGen[k] += since(t0);
#endif
        }
        sf += 12;
        iq.clear(); iq2.clear();
        auto t0 = Clock::now();
        fmOnly.process(pcm[0].data(), frames, iq2);
        tFm += since(t0);
        t0 = Clock::now();
        fmAll.process(pcm[0].data(), frames, iq, side[0].data(), side[1].data(), &st);
        tAll += since(t0);
        for (int k = 0; k < 2; k++) side[k].erase(side[k].begin(), side[k].begin() + (long)frames);
        t0 = Clock::now();
#ifndef KAAL_FM_BENCH_NO_KAVA
        if (resample) { out.clear(); rs.process(iq.data(), iq.size(), out); } else
#endif
        out.swap(iq);
        tRs += since(t0);
        t0 = Clock::now();
        for (auto& x : out) { x *= 0.9f; x = dect2::cf32(std::max(-1.f, std::min(1.f, x.real())), std::max(-1.f, std::min(1.f, x.imag()))); }
        tConv += since(t0);
    }
    const double ms = 1000 / done;
    printf("KAAL-FM generator, %.1f s of signal, one thread (ms of work per second of signal)\n", done);
    printf("  KAAL-M block C (Generator::renderBaseband)   %8.1f\n", tGen[0] * ms);
    printf("  KAAL-M block D (Generator::renderBaseband)   %8.1f\n", tGen[1] * ms);
    printf("  FM modulator alone (MPX + RDS + FM, 456 kHz) %8.1f\n", tFm * ms);
    printf("  sidebands in the modulator (with - without)  %8.1f\n", (tAll - tFm) * ms);
    printf("  modulator inner split (the run with sidebands):\n");
    printf("    broadcast processing (48 kHz)              %8.1f\n", st.audio * ms);
    printf("    48 -> 228 kHz                              %8.1f\n", st.up228 * ms);
    printf("    MPX: limiter, stereo, pilot, RDS           %8.1f\n", st.mpx * ms);
    printf("    228 -> 456 kHz + FM phase + carrier        %8.1f\n", st.fm * ms);
    printf("    channel filter (+-100 kHz)                 %8.1f\n", st.chan * ms);
    printf("    sidebands: stairs, 48 -> 456 kHz, shift    %8.1f\n", st.sides * ms);
    printf("  resample 456 kHz -> %-8.0f                %8.1f\n", resample ? link : (double)kKaalFmRate, tRs * ms);
    printf("  level + clamp                                %8.1f\n", tConv * ms);
    const double total = tGen[0] + tGen[1] + tAll + tRs + tConv;
    printf("  TOTAL (as produceFm: C + D + modulator + resample + clamp) %8.1f  -> load %.3f (cpuLoad counts C + D + modulator: %.3f)\n",
           total * ms, total / done, (tGen[0] + tGen[1] + tAll) / done);
    return 0;
}
