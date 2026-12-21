// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// Developer tool: the KAVL send path stage by stage (not a test, not in ctest).
//   kavl_tx_bench PROFILE [LINK_RATE_HZ=2000000] [CLIP=file] [STAGES=fsrkdt]
// f: LDPC + mapping (frameSymbols) per frame, s: pulse shaping, r: resample to the link rate, k: the app's IQ queue (sink),
// d: ffmpeg encode of CLIP as fast as it goes (x real time, bit rate against the target), t: KavlTx end to end (Start to first IQ, whole clip, CPU).
// Printed per stage: ms per frame, real-time factor (seconds of signal per second of work), CPU in % of one core of the signal's duration.
#include "kavl_tx.h"
#include "live_feed.h"
#include "kavl/kavl_phy.h"
#include "dect2/dsp/resampler.h"

#include <sys/resource.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <string>
#include <thread>

using Clock = std::chrono::steady_clock;
static double since(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }
static double cpuSec(bool children) {
    rusage r;
    getrusage(children ? RUSAGE_CHILDREN : RUSAGE_SELF, &r);
    return r.ru_utime.tv_sec + r.ru_stime.tv_sec + 1e-6 * (r.ru_utime.tv_usec + r.ru_stime.tv_usec);
}
static double cpuAll() { return cpuSec(false) + cpuSec(true); }

int main(int argc, char** argv) {
    const int pi = argc > 1 ? std::atoi(argv[1]) : 7;
    const double link = argc > 2 ? std::atof(argv[2]) : 2e6;
    const std::string clip = argc > 3 ? argv[3] : "";
    const std::string st = argc > 4 ? argv[4] : "fsrkdt";
    const kavl::VideoProfile& vp = kavl::videoProfile(pi);
    const kavl::Modcod& mc = *kavl::modcod(vp.modcod);
    const double gen = kavl::kSps * vp.symRate;
    const double frameSec = kavl::frameSeconds(vp);
    const int H = kavl::kRrcSpan / 2 + 2;
    std::printf("profile %d %s: %dx%d@%d, modcod %d, gen %.0f sps, link %.0f sps, frame %.3f s, video %d kbit/s\n", pi, vp.name, vp.width, vp.height, vp.fps, vp.modcod,
                gen, link, frameSec, kavl::videoKbps(vp));
    auto line = [&](const char* name, double sec, double signalSec, int n) {
        std::printf("  %-22s %9.2f ms/frame  %8.2fx real time  %6.1f %% of a core\n", name, 1000.0 * sec / n, signalSec / sec, 100.0 * sec / signalSec);
    };
    const int N = 8;
    std::vector<uint8_t> pay(static_cast<size_t>(kavl::framePayloadBytes(mc)));
    for (size_t i = 0; i < pay.size(); i++) pay[i] = static_cast<uint8_t>(i * 2654435761u >> 13);
    kavl::Header h;
    h.modcod = mc.id;
    std::vector<kavl::cf> syms = kavl::frameSymbols(mc, h, pay.data());
    if (st.find('f') != std::string::npos) {
        auto t = Clock::now();
        for (int i = 0; i < N; i++) { h.seq = i; syms = kavl::frameSymbols(mc, h, pay.data()); }
        line("LDPC+map (frame)", since(t), N * frameSec, N);
    }
    std::vector<kavl::cf> iq;
    if (st.find('s') != std::string::npos || st.find('r') != std::string::npos) {
        std::vector<kavl::cf> prev(syms.end() - H, syms.end());
        auto t = Clock::now();
        for (int i = 0; i < N; i++) {
            std::vector<kavl::cf> win;
            win.reserve(syms.size() + 2 * static_cast<size_t>(H));
            win.insert(win.end(), prev.end() - H, prev.end());
            win.insert(win.end(), syms.begin(), syms.end());
            win.insert(win.end(), syms.begin(), syms.begin() + H);
            const auto shaped = kavl::Transmitter::shape(win);
            iq.assign(shaped.begin() + static_cast<long>(H) * kavl::kSps, shaped.begin() + static_cast<long>(H + syms.size()) * kavl::kSps);
        }
        line("pulse shaping", since(t), N * frameSec, N);
        {   // the plain scatter loop of the first version: the optimised shaping must give the same samples
            std::vector<kavl::cf> win(syms.end() - H, syms.end());
            win.insert(win.end(), syms.begin(), syms.end());
            win.insert(win.end(), syms.begin(), syms.begin() + H);
            const auto fast = kavl::Transmitter::shape(win);
            const auto& taps = kavl::rrc();
            const long nt = static_cast<long>(taps.size()), half = nt / 2, nOut = static_cast<long>(win.size()) * kavl::kSps;
            std::vector<kavl::cf> ref(static_cast<size_t>(nOut), kavl::cf(0, 0));
            const float g = std::sqrt(static_cast<float>(kavl::kSps));
            for (size_t s = 0; s < win.size(); s++) {
                const kavl::cf v = win[s] * g;
                if (v == kavl::cf(0, 0)) continue;
                for (long k = 0; k < nt; k++) {
                    const long i = static_cast<long>(s) * kavl::kSps + k - half;
                    if (i >= 0 && i < nOut) ref[static_cast<size_t>(i)] += v * taps[static_cast<size_t>(k)];
                }
            }
            double maxd = 0;
            for (long i = 0; i < nOut; i++) maxd = std::max(maxd, static_cast<double>(std::abs(fast[static_cast<size_t>(i)] - ref[static_cast<size_t>(i)])));
            std::printf("    (shaping against the plain loop: max difference %.3g)\n", maxd);
        }
        double e = 0;
        for (auto& x : iq) e += std::norm(x);
        std::printf("    (iq checksum: %zu samples, mean power %.6f)\n", iq.size(), e / iq.size());
    }
    if (st.find('r') != std::string::npos) {
        dect2::RationalResampler rs;
        std::vector<dect2::cf32> out;
        if (std::abs(link - gen) > 0.5 && rs.configure(gen, link)) {
            rs.process(iq.data(), iq.size(), out);   // warm
            auto t = Clock::now();
            for (int i = 0; i < N; i++) { out.clear(); rs.process(iq.data(), iq.size(), out); }
            line("resample to link", since(t), N * frameSec, N);
            std::printf("    (L/M = %d/%d)\n", rs.L(), rs.M());
        } else std::printf("  resample: none (link = generated rate)\n");
    }
    if (st.find('k') != std::string::npos) {   // the queue the controller reads from: copy in, copy out, in pieces of 0.1 s
        std::deque<kavl::cf> q;
        std::vector<kavl::cf> piece(std::max<size_t>(1024, static_cast<size_t>(gen * 0.1)));
        const size_t total = static_cast<size_t>(gen * 4);
        auto t = Clock::now();
        size_t done = 0;
        std::vector<kavl::cf> chunk(iq.size() ? iq : std::vector<kavl::cf>(65536));
        while (done < total) {
            for (size_t i = 0; i < chunk.size(); i++) q.push_back(chunk[i]);
            done += chunk.size();
            while (q.size() >= piece.size()) {
                for (size_t i = 0; i < piece.size(); i++) piece[i] = q[i];
                q.erase(q.begin(), q.begin() + static_cast<long>(piece.size()));
            }
        }
        std::printf("  %-22s %9.2f ms per 1 s of signal  %6.1f %% of a core\n", "app IQ queue", 1000.0 * since(t) / 4, 100.0 * since(t) / (static_cast<double>(done) / gen));
    }
    if (st.find('d') != std::string::npos && !clip.empty()) {
        LiveFeed feed;
        LiveEncode enc;
        enc.keySec = 1;
        enc.soundKbps = vp.soundKbps;
        enc.soundChannels = vp.soundChannels;
        enc.soundFrameMs = vp.soundFrameMs;
        enc.kavaKbit = vp.kavaKbit;
        enc.lowDelay = true;
        enc.airSec = frameSec;
        const int target = kavl::videoKbps(vp) * 9 / 10;
        const double c0 = cpuAll();
        auto t = Clock::now();
        if (!feed.startFile(clip, false, false, vp.width, vp.height, vp.fps, target, enc, "")) { std::printf("  encode failed: %s\n", feed.error().c_str()); return 1; }
        double firstV = -1, lastPts = 0, bytes = 0;
        long nv = 0;
        std::vector<uint8_t> head;
        for (;;) {
            std::vector<kavl::av::Packet> v, a;
            const bool over = feed.ended();
            feed.take(v, a, head);
            for (auto& p : v) { if (firstV < 0) firstV = since(t); nv++; bytes += p.data.size(); lastPts = p.ptsMs; }
            if (over) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        const double wall = since(t);
        feed.stop();
        const double cpu = cpuAll() - c0, sig = lastPts / 1000.0 + 1.0 / vp.fps;
        std::printf("  ffmpeg encode: %ld pictures, %.1f s of video in %.2f s wall = %.2fx real time (%.1f fps), first picture after %.2f s, cpu %.2f s = %.0f %% of a core per signal second (%.1f cores while running)\n",
                    nv, sig, wall, sig / wall, nv / wall, firstV, cpu, 100.0 * cpu / sig, cpu / wall);
        std::printf("    video bit rate %.1f kbit/s against the target %d (budget %d)\n", bytes * 8 / sig / 1000.0, target, kavl::videoKbps(vp));
    }
    if (st.find('t') != std::string::npos && !clip.empty()) {
        KavlTx::Settings s;
        s.profile = pi;
        s.source = 0;
        s.file = clip;
        s.loop = false;
        s.callsign = "BENCH";
        KavlTx tx(s);
        std::vector<kavl::cf> buf(65536);
        const double c0 = cpuAll();
        auto t = Clock::now();
        if (!tx.start()) { std::printf("  end to end: start failed: %s\n", tx.message().c_str()); return 1; }
        double first = -1;
        size_t total = 0;
        while (!tx.finished() && since(t) < 120) {
            const size_t n = tx.read(buf.data(), buf.size());
            if (n && first < 0) first = since(t);
            total += n;
            if (!n) tx.wait(50);
        }
        const double wall = since(t);
        tx.stop();
        const double cpu = cpuAll() - c0;
        std::printf("  end to end: first IQ after %.2f s, %.1f s of IQ in %.2f s wall, cpu %.2f s (%.0f %% of a core average), clip %s\n", first, total / gen, wall, cpu,
                    100.0 * cpu / wall, clip.c_str());
    }
    return 0;
}
