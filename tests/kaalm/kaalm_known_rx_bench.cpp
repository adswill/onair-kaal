// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
//
// Known bits through the real receiver: the part of the pieces lost without them and with them, and the receiver's time.
//   kaalm_known_rx_bench strong|medium|weak|m2|m2medium|m2weak|strong32|m2strong32 fading(0/1) pictures(0/1) runs from to step     C/N in the signal's own width
// With a width in Hz as one more argument: the C/N is in that width, so signals of one sender power meet the same noise, only the receiver with known bits runs,
// and the parts of the time are printed that are silent, played from the backup and played in full.
// Every run hears one round of everything well (45 superframes at 35 dB), then 120 superframes at the C/N. m2 prints its full part and its backup.
#include "known_signal.h"
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <mutex>
#include <thread>
using namespace knownsig;

namespace {
constexpr int kLearn = 45, kTest = 120, kPad = 20000;
double threadSeconds() { timespec t; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t); return (double)t.tv_sec + 1e-9 * (double)t.tv_nsec; }
struct Sum { double full = 0, backup = 0, all = 0, seconds = 0, tried = 0, saved = 0, playedFull = 0, playedBackup = 0, silent = 0; };
double crossing(const std::vector<double>& at, const std::vector<double>& lost, double part) {   // straight lines in the logarithm
    for (size_t i = 0; i + 1 < at.size(); i++)
        if (lost[i] >= part && lost[i + 1] < part) {
            const double a = std::log(std::max(lost[i], 1e-4)), b = std::log(std::max(lost[i + 1], 1e-4));
            return at[i] + (at[i + 1] - at[i]) * (a - std::log(part)) / (a - b);
        }
    return NAN;
}
}  // namespace

int main(int ac, char** av) {
    if (ac < 8) return 2;
    const std::string n = av[1];
    const int kbps = n.find("32") == std::string::npos ? 16 : 32;
    const bool m2 = n.rfind("m2", 0) == 0, fading = atoi(av[2]), pictures = atoi(av[3]);
    const double reference = ac > 8 ? atof(av[8]) : 0;
    const bool medium = n.find("medium") != std::string::npos, weak = n.find("weak") != std::string::npos;
    const int runs = atoi(av[4]);
    const ProtectionLevel level = m2 ? (medium ? ProtectionLevel::MediumBackup : weak ? ProtectionLevel::WeakBackup : ProtectionLevel::StrongBackup)
                                    : medium ? ProtectionLevel::Medium : weak ? ProtectionLevel::Weak : ProtectionLevel::Strong;
    std::vector<double> at;
    for (double v = atof(av[5]); v <= atof(av[6]) + 1e-6; v += atof(av[7])) at.push_back(v);
    const ProfileId id = widthProfileId(1, shareRateIndex(kbps), SignalVariant::Strong);
    const BroadcastProfile p = profileWithLevel(id, level);
    const OfdmConfig oc = ofdmConfigFor(p);
    const double width = OfdmLayout(oc).bandwidthHz(), noiseWidth = reference > 0 ? reference : width;
    const int frame = OfdmLayout(oc).frameSamples();
    Generator g;
    station(g, level, kLearn + kTest, pictures, 5, kbps);
    std::vector<float> x((size_t)kPad, 0.f);
    { const auto y = g.render(); x.insert(x.end(), y.begin(), y.end()); }
    double power = 0;
    for (size_t i = (size_t)kPad; i < x.size(); i++) power += (double)x[i] * x[i] / (double)(x.size() - (size_t)kPad);
    x.insert(x.end(), (size_t)kPad, 0.f);
    std::vector<std::array<Sum, 2>> sum(at.size());
    std::mutex put;
    auto one = [&](size_t a, int run) {
        kaalmtest::Rng r((uint64_t)(1000 * run + 17));
        kaalmtest::Watterson w;
        w.fs = oc.fs; w.fading = fading; w.cfoHz = 7;
        std::vector<float> y = kaalmtest::applyChannel(x, w, 200, width, r, power);
        const size_t learnt = (size_t)kPad + (size_t)kLearn * (size_t)frame;
        for (size_t i = 0; i < y.size(); i++) y[i] += (float)(std::sqrt(power * oc.fs / 2 / (i < learnt ? width : noiseWidth) / std::pow(10, (i < learnt ? 35 : at[a]) / 10)) * r.gauss());
        for (int on = reference > 0; on < 2; on++) {
            KaalmReceiver rx(id, (int)oc.fs);
            rx.setKnownBits(on);
            M2BackupCodec stand;   // silence for every packet: what is played counts here, not its sound nor the codec's time
            stand.decoder = []() -> M2BackupCodec::Decode { return [](const uint8_t*, std::vector<float>& out) { out.insert(out.end(), 2 * 65280, 0.f); }; };
            if (m2) rx.setBackupCodec(stand);
            Sum from, s;
            auto take = [&](Sum& v) {
                const auto& ss = rx.status().slots[0];
                v.full = (double)ss.levelOkCount[m2 ? 1 : 0]; v.backup = (double)ss.levelOkCount[0]; v.all = (double)rx.status().superframes; v.seconds = threadSeconds();
                v.tried = (double)ss.knownTried; v.saved = (double)ss.knownSaved;
                v.playedFull = (double)ss.piecesFull; v.playedBackup = (double)ss.piecesBackup; v.silent = (double)ss.piecesLost;
            };
            bool begun = false;
            for (size_t i = 0; i < y.size(); i += 4800) {
                if (!begun && i > learnt + (size_t)(m2 ? 8 : 2) * (size_t)frame) { take(from); begun = true; }
                rx.feed(&y[i], std::min<size_t>(4800, y.size() - i));
                rx.takeAudio();
            }
            take(s);
            std::lock_guard<std::mutex> l(put);
            Sum& o = sum[a][(size_t)on];
            o.full += s.full - from.full; o.backup += s.backup - from.backup; o.seconds += s.seconds - from.seconds; o.tried += s.tried - from.tried; o.saved += s.saved - from.saved;
            o.playedFull += s.playedFull - from.playedFull; o.playedBackup += s.playedBackup - from.playedBackup; o.silent += s.silent - from.silent;
            o.all += std::max(s.all - from.all, (double)(kTest - (m2 ? 8 : 2) - 1));
        }
    };
    std::atomic<int> next{0};
    std::vector<std::thread> pool;
    for (int i = 0; i < 2; i++) pool.emplace_back([&] { for (int t; (t = next++) < (int)at.size() * runs;) one((size_t)t / (size_t)runs, t % runs); });
    for (auto& t : pool) t.join();
    if (reference > 0) {
        printf("%s %s, %s, %.2f kHz, C/N in %.0f Hz: silent | backup | full %% of the time | CPU %% of a core\n", n.c_str(), fading ? "fading" : "noise", pictures ? "pictures" : "no pictures", width / 1e3, reference);
        for (size_t a = 0; a < at.size(); a++) {
            const Sum& c = sum[a][1];
            const double lost = std::max(0.0, c.all - (m2 ? c.playedFull + c.playedBackup : c.full));   // also what no superframe was found for
            printf("  %6.2f dB (%.2f own)  %6.2f | %6.2f | %6.2f | %5.2f\n", at[a], at[a] + 10 * std::log10(reference / width), 100 * lost / c.all, 100 * c.playedBackup / c.all,
                   100 * (m2 ? c.playedFull : c.full) / c.all, 100 * c.seconds / (c.all * frame / oc.fs));
        }
        return 0;
    }
    printf("%s %s, %s: lost %% before -> after | CPU %% of a core before -> after | tried, saved\n", n.c_str(), fading ? "fading" : "noise", pictures ? "pictures" : "no pictures");
    std::vector<double> lost[4];
    for (size_t a = 0; a < at.size(); a++) {
        const Sum &b = sum[a][0], &c = sum[a][1];
        const double v[4] = {1 - b.full / b.all, 1 - c.full / c.all, 1 - b.backup / b.all, 1 - c.backup / c.all}, secs = b.all * frame / oc.fs;
        for (int i = 0; i < 4; i++) lost[i].push_back(v[i]);
        printf("  %6.2f dB  %6.2f -> %6.2f", at[a], 100 * v[0], 100 * v[1]);
        if (m2) printf("   backup %6.2f -> %6.2f", 100 * v[2], 100 * v[3]);
        printf("  | %5.2f -> %5.2f | %.0f %.0f\n", 100 * b.seconds / secs, 100 * c.seconds / secs, c.tried, c.saved);
    }
    for (int i = 0; i < (m2 ? 4 : 2); i += 2)
        for (double part : {0.1, 0.01}) {
            const double b = crossing(at, lost[i], part), c = crossing(at, lost[i + 1], part);
            printf("  %s%2.0f %% lost: %.2f -> %.2f dB, gain %.2f\n", i ? "backup, " : "", 100 * part, b, c, b - c);
        }
}
