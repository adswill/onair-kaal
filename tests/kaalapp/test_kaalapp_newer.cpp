// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// What the receive window says of the signal: the line with the level, the width and the needed signal-to-noise, and the message for a station this build cannot
// read. Also the receiver opened at a higher sample rate than its profile's own.
#include "auto_rx.h"
#include "kaalm_rx.h"
#include "kaalm_rx_channel.h"
#include "dect2/dsp/resampler.h"
#include "dect2/kaalm/generator.h"
#include "dect2/kaalm/ofdm.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

using namespace dect2;
using namespace dect2::kaalm;
static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); g_fail++; } } while (0)

static const double kRate = 250000;
static const char* const kNewer = "This station uses a newer KAAL signal. Please update KAAL.";

static ProfileId strongOf(int kbps) {
    for (ProfileId id : profileList(1)) if (profileById(id).netKbps == kbps && profileById(id).variant == SignalVariant::Strong) return id;
    return ProfileId::Layered2x24;
}

// to 250 kHz, power 1, with noise at cnDb in widthHz
static std::vector<cf32> onAir(const std::vector<cf32>& bb, double rate, double cnDb, double widthHz) {
    RationalResampler rs;
    rs.configure(rate, kRate);
    std::vector<cf32> iq;
    rs.process(bb.data(), bb.size(), iq);
    double pw = 0;
    for (const cf32& v : iq) pw += std::norm(v);
    const float gain = (float)std::sqrt((double)iq.size() / pw);
    std::mt19937 rng(7);
    std::normal_distribution<float> nd(0, (float)std::sqrt(0.5 * std::pow(10.0, -cnDb / 10) * kRate / widthHz));
    for (cf32& x : iq) x = gain * x + cf32(nd(rng), nd(rng));
    return iq;
}

static std::vector<cf32> station(ProfileId id, ProtectionLevel level, double sec) {
    Generator g;
    g.setProfile(id, level);
    std::vector<float> a((size_t)(sec * 48000));
    for (size_t i = 0; i < a.size(); i++) a[i] = (float)(0.3 * std::sin(2 * M_PI * 440 * (double)i / 48000.0));
    SlotInput s; s.pcm = a; s.channels = 1; s.name = "Mine"; s.callsign = "Mine";
    g.setSlot(0, s);
    StationMetadata md; md.stationName = "Mine"; md.callsign = "Mine";
    g.setMetadata(md);
    return onAir(g.renderBaseband(), g.profile().sampleRate, 20, g.profile().widthHz());
}

// A signal of a later version: the medium level with a preamble word no level has (as laterVersion() in tests/kaalm/test_kaalm_levels.cpp).
static std::vector<cf32> laterVersion(ProfileId id, double sec) {
    OfdmConfig c = ofdmConfigFor(profileWithLevel(id, ProtectionLevel::Medium));
    c.preambleWord = 9;
    const OfdmModulator mod(c);
    std::mt19937 rng(5);
    std::vector<float> x;
    while ((double)x.size() < sec * c.fs) {
        std::vector<uint8_t> bits(mod.layout().bitsPerFrame());
        for (auto& b : bits) b = (uint8_t)(rng() >> 20 & 1);
        const std::vector<float> f = mod.modulateFrame(bits);
        x.insert(x.end(), f.begin(), f.end());
    }
    std::vector<cf> z = analyticSignal(x.data(), x.size());
    Generator g;
    g.setProfile(id, ProtectionLevel::Medium);
    const double centre = g.centerHz();
    for (size_t i = 0; i < z.size(); i++) z[i] *= std::polar(1.f, (float)-std::fmod(2 * M_PI * centre * (double)i / c.fs, 2 * M_PI));
    return onAir(z, c.fs, 20, g.profile().widthHz());
}

static void watchTest() {
    kaalapp::FormatWatch w;
    CHECK(w.tick(true, 0, false, false, kRate) == 0 && !w.newer(), "a newer format through a narrow filter was believed");
    CHECK(w.tick(true, 0, true, false, kRate) == 0 && w.newer(), "a newer format was not noticed");
    w.tick(false, 0, true, false, kRate);
    w.tick(false, 0, false, false, kRate);
    CHECK(w.newer(), "forgotten when the receiver forgot it");
    w.tick(true, 0, true, true, kRate);
    CHECK(!w.newer(), "kept after a superframe was read");
    w.tick(true, 0, true, false, kRate);
    w.clear();
    CHECK(!w.newer(), "kept after clear()");
    CHECK(w.tick(false, 96000, false, false, kRate) == 0 && w.neededRate() == 0, "a needed rate through a narrow filter was believed");
    CHECK(w.tick(false, 96000, true, false, kRate) == 96000 && w.neededRate() == 0, "this radio is fast enough: open the receiver at 96 kHz");
    CHECK(w.tick(false, 96000, true, false, 95950) == 96000, "a radio a little under 96 kHz is fast enough");
    CHECK(w.tick(false, 96000, true, false, 48000) == 0 && w.neededRate() == 96000, "this radio is too slow: say so");
    w.tick(false, 0, true, true, 48000);
    CHECK(w.neededRate() == 0, "the needed rate was kept after a superframe was read");
}

static void textTest() {
    kaalapp::AutoView v;
    CHECK(kaalapp::signalText(v).empty(), "no signal: '%s'", kaalapp::signalText(v).c_str());
    v.bandwidthHz = 7125; v.needDb = 11; v.levelName = "medium";
    CHECK(kaalapp::signalText(v) == "Medium: 7.1 kHz, 11 dB SNR", "'%s'", kaalapp::signalText(v).c_str());
    v.levelName = "extra weak"; v.bandwidthHz = 19617; v.needDb = 2;
    CHECK(kaalapp::signalText(v) == "Extra weak: 19.6 kHz, 2 dB SNR", "'%s'", kaalapp::signalText(v).c_str());
    v.levelName.clear();
    CHECK(kaalapp::signalText(v) == "19.6 kHz, 2 dB SNR", "'%s'", kaalapp::signalText(v).c_str());
    v.needDb = 0;
    CHECK(kaalapp::signalText(v) == "19.6 kHz", "'%s'", kaalapp::signalText(v).c_str());
    CHECK(kaalapp::cannotReadText(false, 0).empty(), "a message for nothing");
    CHECK(kaalapp::cannotReadText(true, 96000) == kNewer, "'%s'", kaalapp::cannotReadText(true, 96000).c_str());
    CHECK(kaalapp::cannotReadText(false, 96000).find("96 kHz") != std::string::npos, "'%s'", kaalapp::cannotReadText(false, 96000).c_str());
}

template <class Rx> static void feed(Rx& rx, const std::vector<cf32>& q) { for (size_t p = 0; p < q.size(); p += 16384) rx.feed(q.data() + p, std::min<size_t>(16384, q.size() - p)); }
static std::vector<cf32> noise(double sec) { return onAir(std::vector<cf32>((size_t)(sec * 48000), cf32(1e-4f, 0)), 48000, -60, 48000); }

// One receiver: the message stays when the station is gone and goes with a lock, a reset and a large retune, not with a small one.
static void receiverTest(int kbps, const std::vector<cf32>& later) {
    const ProfileId id = strongOf(kbps);
    auto newer = [](const kaalapp::KaalmRx& rx) { bool n = false; int rate = 0; rx.cannotRead(n, rate); return n && rx.view().newerFormat && rate == 0; };
    kaalapp::KaalmRx rx(id);
    rx.setSilent(true);
    rx.configure(kRate);
    const std::vector<cf32> none = noise(1);
    feed(rx, none);
    CHECK(!newer(rx), "%d kbit/s: noise was said to be a newer signal", kbps);
    double after = -1;   // believed only while the filter is wide: at worst after a whole search through the widths, 3 s each and more at 4 kbit/s
    for (size_t p = 0; p < later.size() && after < 0; p += 16384) {
        rx.feed(later.data() + p, std::min<size_t>(16384, later.size() - p));
        if (newer(rx)) after = (double)p / kRate;
    }
    printf("%d kbit/s: said to be newer after %.1f s\n", kbps, after);
    CHECK(after >= 0, "%d kbit/s: not said to be newer", kbps);
    feed(rx, noise(12));
    CHECK(newer(rx), "%d kbit/s: forgotten when the station went", kbps);
    rx.retuned(100); feed(rx, none);
    CHECK(newer(rx), "%d kbit/s: forgotten at a step of 100 Hz", kbps);
    rx.retuned(50000); feed(rx, none);
    CHECK(!newer(rx), "%d kbit/s: kept after a large retune", kbps);
    rx.reset(); feed(rx, later);
    CHECK(newer(rx), "%d kbit/s: not noticed again", kbps);
    rx.reset(); feed(rx, none);
    CHECK(!newer(rx), "%d kbit/s: kept after a reset", kbps);
    rx.reset(); feed(rx, later);
    feed(rx, station(id, ProtectionLevel::Medium, 16));
    CHECK(rx.streamLocked() && !newer(rx), "%d kbit/s: locked %d, newer %d after a station it can read", kbps, rx.streamLocked(), newer(rx));
}

// The automatic receiver, told nothing.
static void automaticTest(const std::vector<cf32>& later) {
    kaalapp::AutoReceiver rx;
    rx.setSilent(true);
    rx.configure(kRate);
    feed(rx, later);
    CHECK(rx.view().status == kNewer, "automatic: '%s'", rx.view().status.c_str());
    feed(rx, noise(1));
    CHECK(rx.view().status == kNewer, "automatic, the station gone: '%s'", rx.view().status.c_str());
    rx.retuned(100); feed(rx, noise(1));
    CHECK(rx.view().status == kNewer, "automatic, 100 Hz on: '%s'", rx.view().status.c_str());
    rx.retuned(50000); feed(rx, noise(1));
    CHECK(rx.view().status != kNewer, "automatic: kept after a large retune");
    feed(rx, station(strongOf(16), ProtectionLevel::Medium, 16));
    const kaalapp::AutoView v = rx.view();
    CHECK(v.kind == kaalapp::AutoKind::Music && kaalapp::signalText(v) == "Medium: 7.1 kHz, 11 dB SNR", "automatic: kind %d, '%s', '%s'", (int)v.kind, kaalapp::signalText(v).c_str(), v.status.c_str());
}

// Opened at 96 kHz the receiver reads what it read before; a reset goes back to the profile's own rate.
static void rateTest() {
    const ProfileId id = strongOf(32);
    const std::vector<cf32> q = station(id, ProtectionLevel::Medium, 12);
    kaalapp::KaalmRx rx(id);
    rx.setSilent(true);
    rx.configure(kRate);
    CHECK(rx.openedRate() == 48000, "opened at %d", rx.openedRate());
    for (int rate : {96000, 48000}) {
        if (rate == 96000) rx.openAtRate(rate); else rx.reset();
        feed(rx, q);
        const kaalapp::KaalmRxView v = rx.view();
        CHECK(rx.openedRate() == rate, "opened at %d, not %d", rx.openedRate(), rate);
        CHECK(v.locked && v.superframes >= 3 && !v.slotInfo.empty() && v.slotInfo[0].name == "Mine" && v.levelName == "medium", "at %d: locked %d, %llu superframes, level '%s'", rate, v.locked, (unsigned long long)v.superframes, v.levelName.c_str());
    }
}

int main() {
    watchTest();
    textTest();
    for (int kbps : {4, 16, 32}) receiverTest(kbps, laterVersion(strongOf(kbps), 40));
    automaticTest(laterVersion(strongOf(16), 14));
    rateTest();
    if (g_fail) { printf("%d FAILED\n", g_fail); return 1; }
    printf("OK\n");
    return 0;
}
