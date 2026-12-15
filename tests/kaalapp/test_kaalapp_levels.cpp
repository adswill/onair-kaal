// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Every protection level of every rate that has them, through the receiver of the app (KaalmRx: resampler, channel filter, engine) from 250 kHz IQ: alone, with
// an equal neighbour and with one 10 dB stronger, their edges 200 Hz apart. ARG "only=TEXT" runs the cases whose name holds TEXT.
#include "shard.h"
#include "auto_rx.h"
#include "kaalm_rx.h"
#include "kaalm_rx_channel.h"
#include "width_detect.h"
#include "dect2/dsp/resampler.h"
#include "dect2/kaalm/generator.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

using namespace dect2;
using namespace dect2::kaalm;
static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); g_fail++; } } while (0)

static const double kRate = 250000;

// one station at 250 kHz, power 1
static std::vector<cf32> station(ProfileId id, ProtectionLevel level, double sec, double atHz, const char* name) {
    Generator g;
    g.setProfile(id, level);
    std::vector<float> a((size_t)(sec * 48000));
    for (size_t i = 0; i < a.size(); i++) a[i] = (float)(0.3 * std::sin(2 * M_PI * 440 * (double)i / 48000.0) * (1 + 0.5 * std::sin(2 * M_PI * 1.7 * (double)i / 48000.0)));
    SlotInput s; s.pcm = a; s.channels = 1; s.name = name; s.callsign = name;
    g.setSlot(0, s);
    StationMetadata md; md.stationName = name; md.callsign = name;
    g.setMetadata(md);
    const std::vector<cf32> bb = g.renderBaseband();
    RationalResampler rs;
    rs.configure((double)g.profile().sampleRate, kRate);
    std::vector<cf32> iq;
    rs.process(bb.data(), bb.size(), iq);
    double pw = 0;
    for (const cf32& v : iq) pw += std::norm(v);
    const float gain = (float)std::sqrt((double)iq.size() / pw);
    const std::complex<double> turn = std::polar(1.0, 2 * M_PI * atHz / kRate);
    std::complex<double> osc(1, 0);
    for (size_t i = 0; i < iq.size(); i++) { iq[i] *= gain * cf32((float)osc.real(), (float)osc.imag()); osc *= turn; if (i % 4096 == 0) osc /= std::abs(osc); }
    return iq;
}

struct Out { double first = -1, other = 0, lost = 0; kaalapp::KaalmRxView v; };
static Out receive(kaalapp::KaalmRx& rx, const std::vector<cf32>& q, double stopAfter) {
    Out o;
    for (size_t p = 0; p < q.size(); p += 16384) {
        rx.feed(q.data() + p, std::min<size_t>(16384, q.size() - p));
        o.v = rx.view();
        const double t = (double)p / kRate, dt = 16384 / kRate;
        float snr;
        const bool ok = rx.lockInfo(snr);
        const std::string n = ok && !o.v.slotInfo.empty() ? o.v.slotInfo[0].name : std::string();
        if (n == "Mine" && o.first < 0) o.first = t;
        if (n == "Other") o.other += dt;
        if (o.first >= 0 && n != "Mine") o.lost += dt;
        if (o.first >= 0 && t > o.first + stopAfter) break;
    }
    return o;
}

static void filterTest() {   // a tone inside both bands goes through a change of band without a step
    kaalapp::BandFilter f;
    f.init(48000);
    f.setBand(0, 15000);
    const double w = 2 * M_PI * 700 / 48000;
    std::vector<cf32> all;
    for (int b = 0; b < 40; b++) {
        std::vector<cf32> x(1000);
        for (int i = 0; i < 1000; i++) x[(size_t)i] = std::polar(1.f, (float)std::fmod(w * (b * 1000 + i), 2 * M_PI));
        if (b == 20) f.setBand(300, 900);
        f.process(x);
        all.insert(all.end(), x.begin(), x.end());
    }
    double worst = 0;
    for (size_t i = 3000; i < all.size(); i++) worst = std::max(worst, (double)std::abs(all[i] - std::polar(1.f, (float)std::fmod(w * ((double)i - f.delay()), 2 * M_PI))));
    printf("filter: worst error %.5f over the change of band\n", worst);
    CHECK(worst < 0.005, "the band change left a step of %.4f", worst);
}

// Which receivers the detector asks for by width. A measured width is a few hundred Hz off.
static void matchTest() {
    const bool all[kaalapp::kClasses] = {true, true, true, true, true, true};
    auto place = [](const std::vector<ProfileId>& v, ProfileId id) { for (size_t i = 0; i < v.size(); i++) if (v[i] == id) return (int)i; return -1; };
    for (double err : {-500.0, -250.0, 0.0, 250.0, 500.0}) {
        for (ProfileId id : profileList(1)) {
            if (profileById(id).variant != SignalVariant::Strong) continue;
            for (const LevelInfo& l : protectionLevels(id)) {
                const int at = place(kaalapp::WidthDetector::match(l.widthHz + err, all, 8), id);
                CHECK(at >= 0, "%d kbit/s %s, width %+.0f Hz: no receiver", profileById(id).netKbps, l.name, err);
            }
        }
        // what was asked for before the levels, by a profile's own width alone, still comes first and in the same order; at most one receiver per rate on top
        for (int n = 1; n <= kMaxVariantStations; n++)
            for (ProfileId id : profileList(n)) {
                const double w = profileById(id).widthHz() + err;
                if (!profileById(id).available || w <= 0) continue;
                std::vector<std::pair<double, ProfileId>> near;
                for (int k = 1; k <= kMaxVariantStations; k++)
                    for (ProfileId o : profileList(k)) {
                        const BroadcastProfile& p = profileById(o);
                        const double d = std::fabs(p.widthHz() - w);
                        if (p.available && d <= std::max(1500.0, 0.10 * p.widthHz())) near.push_back({d, o});
                    }
                std::sort(near.begin(), near.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
                const auto got = kaalapp::WidthDetector::match(w, all, 8);
                const size_t old = std::min<size_t>(8, near.size());
                CHECK(got.size() >= old && got.size() <= old + 5, "%s, width %+.0f Hz: %zu receivers, %zu before", profileById(id).name, err, got.size(), old);
                for (size_t i = 0; i < old && i < got.size(); i++)
                    CHECK(std::fabs(std::fabs(profileById(got[i]).widthHz() - w) - near[i].first) < 1e-6, "%s, width %+.0f Hz: place %zu changed", profileById(id).name, err, i);
            }
    }
}

static const LevelInfo& levelOf(const std::vector<LevelInfo>& l, ProtectionLevel p) { for (const auto& i : l) if (i.level == p) return i; return l.front(); }
static void addNoise(std::vector<cf32>& q, double cnDb, double widthHz) {
    std::mt19937 rng(7);
    std::normal_distribution<float> nd(0, (float)std::sqrt(0.5 * std::pow(10.0, -cnDb / 10) * kRate / widthHz));
    for (cf32& x : q) x += cf32(nd(rng), nd(rng));
}

// The sender goes from its narrowest level to its widest and back: the filter opens again and follows.
static void changeTest(ProfileId id) {
    std::vector<cf32> q;
    const ProtectionLevel seq[] = {ProtectionLevel::ExtraStrong, protectionLevels(id).back().level, ProtectionLevel::Strong};
    const double part = 16;
    for (ProtectionLevel l : seq) { auto s = station(id, l, part, 0, "Mine"); s.resize((size_t)(part * kRate)); q.insert(q.end(), s.begin(), s.end()); }
    const auto list = protectionLevels(id);
    addNoise(q, 22, list.front().widthHz);
    kaalapp::KaalmRx rx(id);
    rx.setSilent(true);
    rx.configure(kRate);
    double at[3] = {-1, -1, -1};
    for (size_t p = 0; p < q.size(); p += 16384) {
        rx.feed(q.data() + p, std::min<size_t>(16384, q.size() - p));
        const double t = (double)p / kRate;
        const int i = std::min(2, (int)(t / part));
        float snr;
        if (at[i] < 0 && rx.lockInfo(snr) && std::fabs(rx.view().bandwidthHz - levelOf(list, seq[i]).widthHz) < 1) at[i] = t - i * part;
    }
    printf("change of level at %d kbit/s: received after %.1f, %.1f, %.1f s\n", profileById(id).netKbps, at[0], at[1], at[2]);
    for (double a : at) CHECK(a >= 0 && a <= 13, "a level not received within 13 s of the change");
}

// The automatic receiver, told nothing: each level 4 dB above what it needs.
static void autoTest(ProfileId id, const LevelInfo& l) {
    std::vector<cf32> q = station(id, l.level, 22, 40, "Mine");
    addNoise(q, l.neededCnDb + 4, l.widthHz);
    kaalapp::AutoReceiver rx;
    rx.setSilent(true);
    rx.configure(kRate);
    double first = -1;
    float width = 0;
    bool newer = false;
    for (size_t p = 0; p < q.size() && first < 0; p += 16384) {
        rx.feed(q.data() + p, std::min<size_t>(16384, q.size() - p));
        const auto v = rx.viewShared();
        newer = newer || v->status == kaalapp::cannotReadText(true, 0) || v->status.find("too wide for this radio") != std::string::npos;
        if (v->kind == kaalapp::AutoKind::Music && v->stationName == "Mine") { first = (double)p / kRate; width = (float)v->bandwidthHz; }
    }
    const kaalapp::AutoView v = rx.view();
    printf("automatic, %d %s: first %.1f s, width %.0f, detector %.0f, %d receivers\n", profileById(id).netKbps, l.name, first, width, v.detectedWidthHz, rx.variantReceivers());
    fflush(stdout);
    CHECK(!newer, "automatic, %d kbit/s %s: said to be a newer signal or too wide", profileById(id).netKbps, l.name);
    CHECK(first >= 0 && first <= 16, "automatic, %d kbit/s %s: after %.1f s", profileById(id).netKbps, l.name, first);
    CHECK(first < 0 || std::fabs(width - l.widthHz) < 1, "automatic, %d kbit/s %s: width %.0f", profileById(id).netKbps, l.name, width);
}

// Alone, but 4 kHz off: taken as fast as before, there is nothing at the tuned centre to look for.
static void asideTest(ProfileId id) {
    const auto list = protectionLevels(id);
    std::vector<cf32> q = station(id, ProtectionLevel::Strong, 12, 4000, "Mine");
    addNoise(q, 22, levelOf(list, ProtectionLevel::Strong).widthHz);
    kaalapp::KaalmRx rx(id);
    rx.setSilent(true);
    rx.configure(kRate);
    const Out o = receive(rx, q, 3);
    printf("4 kHz off at %d kbit/s: first %.1f s, cfo %.0f\n", profileById(id).netKbps, o.first, o.v.cfoHz);
    CHECK(o.first >= 0 && o.first < 4 && o.lost == 0, "a station 4 kHz off: first %.1f s, lost %.1f s", o.first, o.lost);
}

int main(int argc, char** argv) {
    Shard shard(argc, argv);
    std::string only;
    for (int i = 1; i < argc; i++) if (!std::strncmp(argv[i], "only=", 5)) only = argv[i] + 5;
    if (shard.index == 0) { filterTest(); matchTest(); }
    int levels = 0;
    for (int rate : {4, 8, 16, 32})
        for (ProfileId id : profileList(1)) {
            if (profileById(id).netKbps != rate || profileById(id).variant != SignalVariant::Strong) continue;
            const auto list = protectionLevels(id);
            if (shard.mine() && only.empty()) { changeTest(id); asideTest(id); }
            for (const LevelInfo& l : list) {
                levels++;
                if (shard.mine() && (only.empty() || only == "auto")) autoTest(id, l);
                for (int kind = 0; kind < 3; kind++) {
                    const bool run = shard.mine();
                    const std::string name = std::to_string(rate) + " " + l.name + (kind == 0 ? ", alone" : kind == 1 ? ", equal neighbour" : ", neighbour +10 dB");
                    if (!run || (!only.empty() && name.find(only) == std::string::npos)) continue;
                    const double limit = kind == 2 ? 20 : 8, cfo = 40;
                    std::vector<cf32> q = station(id, l.level, limit + 8, cfo, "Mine");
                    if (kind) {   // above and below in turn; it starts 0.37 s later, so the two never share their symbol timing
                        const double side = levels % 2 ? 1 : -1, other = list[1].widthHz;
                        const std::vector<cf32> n = station(id, ProtectionLevel::Strong, limit + 8, cfo + side * (0.5 * (l.widthHz + other) + 200), "Other");
                        const float g = kind == 2 ? std::sqrt(10.f) : 1.f;
                        const size_t lag = (size_t)(0.37 * kRate);
                        for (size_t i = lag; i < q.size() && i - lag < n.size(); i++) q[i] += g * n[i - lag];
                    }
                    addNoise(q, l.neededCnDb + 4, l.widthHz);
                    kaalapp::KaalmRx rx(id);
                    rx.setSilent(true);
                    rx.configure(kRate);
                    const Out o = receive(rx, q, 6);
                    printf("%-40s first %.1f s, other %.1f s, lost %.1f s, width %.0f, cfo %.0f\n", name.c_str(), o.first, o.other, o.lost, o.v.bandwidthHz, o.v.cfoHz);
                    fflush(stdout);
                    CHECK(o.first >= 0, "%s: not received", name.c_str());
                    CHECK(o.lost == 0, "%s: lost for %.1f s", name.c_str(), o.lost);
                    if (o.first >= 0) CHECK(std::fabs(o.v.bandwidthHz - l.widthHz) < 1, "%s: width %.0f, sent %.0f", name.c_str(), o.v.bandwidthHz, l.widthHz);
                }
            }
        }
    CHECK(levels == 23, "%d levels, 23 expected", levels);
    if (g_fail) { printf("%d FAILED\n", g_fail); return 1; }
    printf("OK\n");
    return 0;
}
