// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Measurement tool, run by hand: not a test and not built by CMake. How much less signal a 16 kbit/s superframe needs when the receiver knows some of its
// bytes already (their soft bits are set to certain before the code is decoded). Three threads.
//   kaalm_known_bench extrastrong|strong|medium|weak|extraweak|m2 fading(0/1) trials [seed]
// Every trial finds the C/N (in the signal's own width, steps of 0.05 dB) from which its piece decodes, for each case with the same noise:
//   a nothing known   b the picture record   c and the control block without superframe, time and checksum   d all of both
// and prints the C/N at which 10 % and 1 % of the pieces are lost. Per code block too.
#include "dect2/kaalm/generator.h"
#include "dect2/kaalm/m2.h"
#include "dect2/kaalm/receiver.h"
#include "hf_channel.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
using namespace dect2::kaalm;
using Bytes = std::vector<uint8_t>;

namespace {
constexpr float kSure = 1000.f;
constexpr double kStep = 0.05;
constexpr int kPad = 4096;

void know(std::vector<float>& llr, const MultilevelMapper& m, const Bytes& info, const std::vector<uint8_t>& knownBytes) {
    for (size_t i = 0; i < knownBytes.size() * 8; i++)
        if (knownBytes[i >> 3]) llr[m.codedPosition(0, i)] = (info[i >> 3] >> (7 - (i & 7))) & 1 ? -kSure : kSure;
}
void controlKnown(std::vector<uint8_t>& k, bool all) {
    for (size_t i = 0; i < kControlBytes; i++) k[i] = all || !((i >= 7 && i < 15) || i >= 84);
}
// Codeword by codeword.
std::vector<bool> words(const MultilevelMapper& m, const std::vector<float>& llr, const Bytes& info) {
    const LevelPlan& lp = m.levels()[0];
    const auto d = m.decodeLevel(0, llr);
    const std::vector<uint8_t> want = m.levelBits(0, info);
    std::vector<bool> ok;
    for (int c = 0; c < lp.codewords; c++) ok.push_back(std::equal(want.begin() + c * lp.n, want.begin() + (c + 1) * lp.n, d.hardBits.begin() + c * lp.n));
    return ok;
}
struct Stat {
    std::vector<double> t;
    void print(const char* name) {
        std::sort(t.begin(), t.end());
        const size_t n = t.size();
        double mean = 0;
        for (double v : t) mean += v / (double)n;
        printf("  %-22s mean %6.2f  10%% lost %6.2f  1%% lost %6.2f dB\n", name, mean, t[n - 1 - n / 10], t[n - 1 - n / 100]);
    }
};
// The lowest step in lo .. hi that is ok (hi when none is).
template <class F> int lowest(int lo, int hi, F ok) {
    while (lo < hi) { const int m = lo + (hi - lo) / 2; if (ok(m)) hi = m; else lo = m + 1; }
    return lo;
}
}  // namespace

ProtectionLevel levelNamed(const std::string& n) {
    return n == "extrastrong" ? ProtectionLevel::ExtraStrong : n == "strong" ? ProtectionLevel::Strong : n == "medium" ? ProtectionLevel::Medium : n == "extraweak" ? ProtectionLevel::ExtraWeak : ProtectionLevel::Weak;
}
int main(int ac, char** av) {
    if (ac < 4) return 2;
    const bool m2 = !strcmp(av[1], "m2"), fading = atoi(av[2]) != 0;
    const int trials = atoi(av[3]), seed = ac > 4 ? atoi(av[4]) : 1;
    const BroadcastProfile p = m2 ? m2BroadcastProfile()
        : profileWithLevel(widthProfileId(1, 3, SignalVariant::Strong), levelNamed(av[1]));
    const OfdmConfig oc = m2 ? m2OfdmConfig(M2Profile()) : ofdmConfigFor(p);
    const OfdmReceiver rx(oc);
    const OfdmModulator mod(oc);
    const M2Format fmt;
    const int S = m2 ? fmt.profile().spread : 1, frames = m2 ? 2 * S : 1;
    std::unique_ptr<MultilevelMapper> own;
    if (!m2) own = std::make_unique<MultilevelMapper>(p, 0);
    const MultilevelMapper& map = m2 ? fmt.full() : *own;
    const LevelPlan& lp = map.levels()[0];
    const char* names[4] = {"a nothing", "b picture", "c + control", "d all"};
    // what is known of the (full) payload and of the backup
    std::vector<std::vector<uint8_t>> known(4, std::vector<uint8_t>(lp.infoBytes, 0)), knownBackup(4, std::vector<uint8_t>(kM2BackupBytes, 0));
    const size_t pic = m2 ? kM2FullUsedBytes - kPictureRecordBytes : slotPayloadLayout(p, computeBudget(p).slots[0]).pictureRecOff.at(0);
    for (int c = 1; c < 4; c++) {
        std::fill(known[c].begin() + (long)pic, known[c].end(), 1);
        if (c >= 2) controlKnown(m2 ? knownBackup[c] : known[c], c == 3);
    }
    printf("%s %s: %zu bytes, %d x n %d k %d, picture at %zu, width %.2f kHz, %d trials\n", av[1], fading ? "fading" : "noise", lp.infoBytes, lp.codewords, lp.n, lp.k, pic, rx.layout().bandwidthHz() / 1e3, trials);
    std::vector<Stat> piece(4), backup(4);
    std::vector<std::vector<Stat>> word(4, std::vector<Stat>((size_t)lp.codewords));
    const int lo = (int)((fading ? -6 : -2) / kStep), hi = (int)((fading ? 45 : 22) / kStep);
    std::mutex put;
    auto trial = [&](int t) {
        kaalmtest::Rng r((uint64_t)(seed * 100000 + t));
        auto rnd = [&](size_t n) { Bytes b(n); for (auto& v : b) v = (uint8_t)(r.next() >> 20); return b; };
        std::vector<Bytes> full, back;
        std::vector<float> x(kPad, 0.f);
        M2Sender tx;
        for (int f = 0; f < frames; f++) {
            full.push_back(rnd(m2 ? kM2FullUsedBytes : lp.infoBytes));
            full.back().resize(lp.infoBytes, 0);
            back.push_back(rnd(kM2BackupBytes));
            std::vector<uint8_t> bits(mod.layout().bitsPerFrame(), 0);
            if (m2) bits = tx.next(full.back(), back.back()); else map.encode({full.back()}, bits);
            const std::vector<float> y = mod.modulateFrame(bits);
            x.insert(x.end(), y.begin(), y.end());
        }
        x.insert(x.end(), kPad, 0.f);
        kaalmtest::Watterson w;
        w.fs = oc.fs; w.fading = fading;
        x = kaalmtest::applyChannel(x, w, 200, rx.layout().bandwidthHz(), r, 1);
        std::vector<float> g(x.size());
        for (float& v : g) v = (float)r.gauss();
        std::vector<std::map<int, std::vector<float>>> soft((size_t)frames);
        auto frameSoft = [&](int f, int step) -> const std::vector<float>& {
            auto& s = soft[(size_t)f][step];
            if (!s.empty()) return s;
            const double sd = oc.outRms * std::sqrt(oc.fs / 2.0 / rx.layout().bandwidthHz() / std::pow(10, step * kStep / 10));
            const int len = mod.layout().frameSamples(), from = f * len;
            std::vector<float> y(x.begin() + from, x.begin() + std::min<long>((long)x.size(), from + len + 2 * kPad));
            for (size_t i = 0; i < y.size(); i++) y[i] += (float)sd * g[(size_t)from + i];
            const auto z = analyticSignal(y.data(), y.size());
            return s = rx.demodulateFrame(z, kPad, 0).llr;
        };
        for (int n = 0; n + S <= frames; n++) {
            std::vector<std::vector<int>> at(4, std::vector<int>((size_t)lp.codewords, hi));
            for (int c = 0; c < 4; c++) {
                std::map<int, std::vector<bool>> done;
                auto ok = [&](int step) -> const std::vector<bool>& {
                    auto& d = done[step];
                    if (!d.empty()) return d;
                    std::vector<float> all = frameSoft(n, step);
                    if (m2) for (size_t i = 0; i < all.size(); i++) if (fmt.delays()[i]) all[i] = frameSoft(n + fmt.delays()[i], step)[i];
                    std::vector<float> llr = map.levelLlrFromFrame(0, all);
                    know(llr, map, full[(size_t)n], known[(size_t)c]);
                    return d = words(map, llr, full[(size_t)n]);
                };
                int worst = lo;
                for (int k = 0; k < lp.codewords; k++) {
                    const int v = lowest(lo, hi, [&](int s) -> bool { return ok(s)[(size_t)k]; });
                    { std::lock_guard<std::mutex> l(put); word[(size_t)c][(size_t)k].t.push_back(v * kStep); }
                    worst = std::max(worst, v);
                }
                { std::lock_guard<std::mutex> l(put); piece[(size_t)c].t.push_back(worst * kStep); }
                if (!m2) continue;
                const double b1 = kStep * lowest(lo, hi, [&](int s) -> bool {
                    std::vector<float> llr = fmt.backup().levelLlrFromFrame(0, frameSoft(n, s));   // the backup of the first frame that is there at step n + S - 1
                    const Bytes& b = n >= S - 1 ? back[(size_t)(n - (S - 1))] : Bytes();
                    Bytes info = b;
                    info.resize(kM2BackupBytes, 0);
                    know(llr, fmt.backup(), info, knownBackup[(size_t)c]);
                    return words(fmt.backup(), llr, info)[0];
                });
                std::lock_guard<std::mutex> l(put);
                backup[(size_t)c].t.push_back(b1);
            }
        }
    };
    std::atomic<int> nextTrial{0};
    std::vector<std::thread> pool;
    for (int i = 0; i < 3; i++) pool.emplace_back([&] { for (int t; (t = nextTrial++) < trials;) trial(t); });
    for (auto& t : pool) t.join();
    for (int c = 0; c < 4; c++) {
        piece[(size_t)c].print(names[c]);
        for (int k = 0; k < lp.codewords; k++) { char s[32]; snprintf(s, sizeof s, "    code block %d", k); word[(size_t)c][(size_t)k].print(s); }
    }
    if (m2) for (int c = 0; c < 4; c++) { char s[32]; snprintf(s, sizeof s, "backup, %s", names[c]); backup[(size_t)c].print(s); }
}
