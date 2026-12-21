// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// Developer tool: CPU cost of the receiver per Listen mode (AutoReceiver::setMode), paced at real time.
//   kaal_mode_bench idle [SECONDS=10] [RATE_HZ=250000] [MODES=0,1,...,14]   noise only: the cost of searching with nothing on the air
//   kaal_mode_bench kaalm PROFILE [SECONDS] [RATE_HZ]                       a KAAL-M station through mode 0
//   kaal_mode_bench kams|txkaalm ...                                         KAMS signal through mode 8 / transmit side timing
// Printed per row: share of one core used by the feeding thread and by the whole process (all threads, so idle workers count too).
#include "auto_rx.h"
#include "dect2/kaalm/generator.h"
#include "dect2/narrow/narrow.h"
#include "dect2/narrow/textpack.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <random>
#include <sstream>
#include <thread>
#include <vector>
#ifdef __APPLE__
#include <mach/mach.h>
#include <pthread.h>
#endif

using namespace dect2;
using Clock = std::chrono::steady_clock;

static double cpuOf(clockid_t id) { timespec ts; clock_gettime(id, &ts); return (double)ts.tv_sec + 1e-9 * (double)ts.tv_nsec; }
static double thrCpu() { return cpuOf(CLOCK_THREAD_CPUTIME_ID); }
static double procCpu() { return cpuOf(CLOCK_PROCESS_CPUTIME_ID); }

static const char* kNames[] = {"auto", "KAAL-M", "KAAL-AM", "KAAL-FM", "KAAN", "KAAN stereo", "KAAN-TV", "KAAL-HF", "KAMS", "KAPS", "KASA", "KAAL-Lite", "KACW", "KASI", "KAVL"};

static void addNoise(std::vector<cf32>& iq, float sd, unsigned seed) {
    std::mt19937 rng(seed);
    std::normal_distribution<float> nd(0.f, sd);
    for (cf32& v : iq) v += cf32(nd(rng), nd(rng));
}

// per-thread CPU seconds since the thread began (macOS only): shows which worker threads burn
static void dumpThreads(double wall) {
#ifdef __APPLE__
    thread_act_array_t th; mach_msg_type_number_t cnt = 0;
    if (task_threads(mach_task_self(), &th, &cnt) != KERN_SUCCESS) return;
    for (mach_msg_type_number_t i = 0; i < cnt; i++) {
        thread_basic_info_data_t bi; mach_msg_type_number_t n = THREAD_BASIC_INFO_COUNT;
        if (thread_info(th[i], THREAD_BASIC_INFO, (thread_info_t)&bi, &n) != KERN_SUCCESS) continue;
        const double s = bi.user_time.seconds + 1e-6 * bi.user_time.microseconds + bi.system_time.seconds + 1e-6 * bi.system_time.microseconds;
        char nm[64] = "";
        if (pthread_t pt = pthread_from_mach_thread_np(th[i])) pthread_getname_np(pt, nm, sizeof nm);
        if (s > 0.02) printf("    thread %u %-20s %6.2f s cpu = %5.1f %% of wall\n", (unsigned)i, nm, s, 100 * s / wall);
    }
#else
    (void)wall;
#endif
}

// memory of this process now, in MB: the footprint the system charges (macOS), else the resident set
static double footprintMB() {
#ifdef __APPLE__
    task_vm_info_data_t vi; mach_msg_type_number_t n = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&vi, &n) == KERN_SUCCESS) return vi.phys_footprint / 1048576.0;
#endif
    return 0;
}

// feeds iq (looped) to a fresh AutoReceiver in 16384-sample blocks at real time for secs; returns {feed thread %, process %}
static void runRx(int mode, const std::vector<cf32>& iq, double rate, double secs, const char* label, bool async) {
    const double fp0 = footprintMB();
    kaalapp::AutoReceiver rx;
    rx.setSilent(true);
    if (getenv("BENCH_STAGES")) fprintf(stderr, "  ctor +%.1f\n", footprintMB() - fp0);
    rx.setMode(mode);
    rx.configure(rate);
    if (getenv("BENCH_STAGES")) fprintf(stderr, "  configure +%.1f\n", footprintMB() - fp0);
    if (async) rx.setAsync(true);
    const size_t chunk = 16384;
    double stream = 0;
    size_t o = 0;
    double c0 = thrCpu(), p0 = procCpu();
    auto w0 = Clock::now();
    const double warm = 3;   // the first seconds (one-off start-up of the lanes' tables and worker threads) are not counted
    bool counting = false;
    double streamAt0 = 0;
    while (stream < secs + warm) {
        if (!counting && stream >= warm) { counting = true; c0 = thrCpu(); p0 = procCpu(); w0 = Clock::now(); streamAt0 = stream; }
        const size_t m = std::min(chunk, iq.size() - o);
        rx.feed(iq.data() + o, m);
        if (getenv("BENCH_STAGES") && o == 0) fprintf(stderr, "  first feed +%.1f\n", footprintMB() - fp0);
        o = (o + m) % iq.size();
        stream += (double)m / rate;
        const double ahead = (stream - streamAt0) - std::chrono::duration<double>(Clock::now() - w0).count();
        if (ahead > 0) std::this_thread::sleep_for(std::chrono::duration<double>(ahead));
    }
    const double wall = std::chrono::duration<double>(Clock::now() - w0).count();
    const double c = thrCpu() - c0, p = procCpu() - p0;
    const kaalapp::AutoView v = rx.view();
    printf("RX  %-12s %-14s rate %7.0f | feed thread %5.1f %% | process %5.1f %% | mem +%6.1f MB (%6.1f) | %s\n", kNames[mode], label, rate, 100 * c / wall, 100 * p / wall,
           footprintMB() - fp0, footprintMB(), v.kind == kaalapp::AutoKind::Music ? "locked" : "no lock");
    if (getenv("BENCH_THREADS")) dumpThreads(wall);
    fflush(stdout);
}

static void noiseOnly(std::vector<cf32>& iq, size_t n) { iq.assign(n, cf32(0, 0)); addNoise(iq, 0.01f, 5); }

int main(int argc, char** argv) {
    const std::string cmd = argc > 1 ? argv[1] : "";
    if (cmd == "idle") {
        const double secs = argc > 2 ? atof(argv[2]) : 10, rate = argc > 3 ? atof(argv[3]) : 250000;
        std::vector<int> modes;
        if (argc > 4) { std::stringstream ss(argv[4]); std::string t; while (std::getline(ss, t, ',')) modes.push_back(atoi(t.c_str())); }
        else for (int i = 0; i <= 14; i++) modes.push_back(i);
        std::vector<cf32> iq;
        noiseOnly(iq, (size_t)(rate * 4));
        for (int m : modes) runRx(m, iq, rate, secs, "idle(noise)", false);
        return 0;
    }
    if (cmd == "kaalm") {
        const int id = argc > 2 ? atoi(argv[2]) : 0;
        const double secs = argc > 3 ? atof(argv[3]) : 15, rate = argc > 4 ? atof(argv[4]) : 250000;
        kaalm::Generator g;
        g.setProfile((kaalm::ProfileId)id);
        for (int s = 0; s < g.profile().slots; s++) {
            kaalm::SlotInput in;
            in.pcm.resize((size_t)(12 * 48000) * 2);
            for (size_t i = 0; i < in.pcm.size() / 2; i++) in.pcm[2 * i] = in.pcm[2 * i + 1] = (float)(0.3 * std::sin(2 * M_PI * (440.0 + 220 * s) * (double)i / 48000.0));
            in.channels = 2; in.name = "Bench"; in.callsign = "BENCH";
            g.setSlot(s, in);
        }
        const auto t0 = Clock::now();
        const double c0 = thrCpu();
        const std::vector<cf32> bb = g.renderBaseband();
        const double gc = thrCpu() - c0, gw = std::chrono::duration<double>(Clock::now() - t0).count();
        printf("TX  KAAL-M profile %d: %.2f s of signal in %.2f s cpu (%.1f %% of real time)\n", id, (double)bb.size() / 48000.0, gc, 100 * gc / ((double)bb.size() / 48000.0)); (void)gw;
        const size_t n = (size_t)((double)bb.size() * rate / 48000.0);
        std::vector<cf32> iq(n);
        for (size_t i = 0; i < n; i++) { const double p = (double)i * 48000.0 / rate; const size_t k = (size_t)p; const float u = (float)(p - (double)k); iq[i] = bb[std::min(k, bb.size() - 1)] * (1 - u) + bb[std::min(k + 1, bb.size() - 1)] * u; }
        addNoise(iq, 0.01f, 3);
        runRx(0, iq, rate, secs, ("profile " + std::to_string(id)).c_str(), false);
        return 0;
    }
    if (cmd == "kams") {   // three speeds, 48 kHz, one message repeated
        const double secs = argc > 2 ? atof(argv[2]) : 15;
        const double rate = 48000;
        const std::vector<uint8_t> msg = narrow::packText("CQ CQ de LY1KA KAMS test");
        const size_t total = (size_t)(rate * 40);
        std::vector<cf32> mix(total);
        struct Band { narrow::Profile p; double off, every; } bands[] = {{narrow::Profile::Fast, -12000, 4}, {narrow::Profile::Balanced, 0, 8}, {narrow::Profile::Ultra, 12000, 40}};
        double txc = 0, txs = 0;
        for (const Band& b : bands) {
            const double c0 = thrCpu();
            const auto s = narrow::modulate(b.p, msg);
            txc += thrCpu() - c0; txs += (double)s.size() / rate;
            for (double at = 1.0; at * rate + (double)s.size() < (double)total; at += b.every) {
                const size_t a0 = (size_t)(at * rate);
                for (size_t i = 0; i < s.size(); i++) { const double ph = 2 * M_PI * b.off * (double)(a0 + i) / rate; mix[a0 + i] += 0.25f * s[i] * cf32((float)std::cos(ph), (float)std::sin(ph)); }
            }
        }
        printf("TX  KAMS modulate (3 speeds): %.2f s of signal in %.3f s cpu (%.2f %% of real time)\n", txs, txc, 100 * txc / txs);
        addNoise(mix, 0.004f, 7);
        runRx(8, mix, rate, secs, "3 speeds", false);
        return 0;
    }
    fprintf(stderr, "usage: kaal_mode_bench idle|kaalm|kams ...\n");
    return 2;
}
