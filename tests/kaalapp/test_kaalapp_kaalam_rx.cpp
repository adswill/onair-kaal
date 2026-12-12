// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The app's automatic receiver and KAAL-AM 1.8 (KaalAmMode::Digital: the AM part plus a KAAL-M block below the carrier, no pilot, no text):
//  1. it finds the signal by itself, shows the block's station (name, now playing, picture), says digital, and plays it;
//  2. the same signal with the block cut out part way: it goes on playing the AM part, as "KAAL-AM", mono.
#include "auto_rx.h"
#include "kaal_am.h"
#include "dect2/kaalm/generator.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

using namespace kaalapp;
using namespace dect2;
static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); g_fail++; } } while (0)

// left 440 Hz, right 660 Hz, a little noise
static std::vector<float> programme(double sec) {
    const size_t n = (size_t)(sec * 48000);
    std::vector<float> x(2 * n);
    std::mt19937 rng(5);
    std::normal_distribution<double> nd(0, 1);
    for (size_t i = 0; i < n; i++) {
        const double t = i / 48000.0;
        x[2 * i] = (float)(0.3 * std::sin(2 * M_PI * 440 * t) + 0.01 * nd(rng));
        x[2 * i + 1] = (float)(0.3 * std::sin(2 * M_PI * 660 * t) + 0.01 * nd(rng));
    }
    return x;
}

// KAAL-AM 1.8 as the transmitter makes it, its block cut out (a null block) from cutSec on, plus noise (the block about 24 dB over the noise in its band)
static std::vector<cf32> signal(const std::vector<float>& pcm, double cutSec) {
    const bool withBlock = cutSec > 0;
    const size_t frames = pcm.size() / 2;
    std::vector<cf32> blk;
    if (withBlock) {
        kaalm::Generator g;
        g.setProfile((kaalm::ProfileId)kKaalAmBlockProfile);
        kaalm::SlotInput in;
        in.channels = 2; in.name = "Radio Amber"; in.callsign = "AMBR"; in.pcm = pcm;
        g.setSlot(0, in);
        kaalm::StationMetadata md;
        md.stationName = "Radio Amber"; md.callsign = "AMBR"; md.nowPlaying = "Test tones";
        g.setMetadata(md);
        g.setSlotMetadata(0, md);
        kaalm::Picture pic; pic.id = 7; pic.title = "cover";
        for (int i = 0; i < 900; i++) pic.data.push_back((uint8_t)(i * 13 + 5));
        g.setPictures({pic});
        blk = g.renderBaseband();
        blk.resize(frames, cf32(0, 0));
    }
    KaalAmModulator mod(KaalAmMode::Digital);
    std::vector<cf32> iq;
    for (size_t o = 0; o < frames; o += 4800) {
        const size_t n = std::min<size_t>(4800, frames - o);
        mod.process(pcm.data() + 2 * o, n, iq, withBlock && o < (size_t)(cutSec * 48000) ? blk.data() + o : nullptr);
    }
    std::mt19937 rng(11);
    std::normal_distribution<double> nd(0, 1);
    const double carrier = std::pow(kKaalAmOutScale, 2);
    const double n0 = carrier * std::pow(10.0, kKaalAmBlockDb / 10) / std::pow(10.0, 24.0 / 10) / (2 * kKaalAmBlockHalfHz);
    const double sigma = std::sqrt(n0 * 48000 / 2);
    for (auto& v : iq) v += cf32((float)(sigma * nd(rng)), (float)(sigma * nd(rng)));
    return iq;
}

struct Run { AutoView v, at; size_t tapped = 0, tappedAfter = 0; int others = 0; };
// atSec: also keep the view at that time, and count the sound played after it
static Run receive(const std::vector<cf32>& iq, double atSec = 1e9) {
    AutoReceiver rx;
    rx.setSilent(true);
    rx.configure(48000);
    Run r;
    bool after = false;
    rx.setAudioTap([&](const int16_t*, size_t n) { r.tapped += n; if (after) r.tappedAfter += n; });
    for (size_t at = 0; at < iq.size(); at += 4096) {
        if (!after && at >= (size_t)(atSec * 48000)) { after = true; r.at = rx.view(); }
        rx.feed(iq.data() + at, std::min<size_t>(4096, iq.size() - at));
        const auto v = rx.viewShared();   // once KAAL-AM plays, no KAAL-M receiver of the main set (one locking on the block) may take over
        if (v->kind == AutoKind::Music && v->profileText != "KAAL-AM") r.others++;
    }
    r.v = rx.view();
    printf("  kind %d, station '%s' callsign '%s' now playing '%s', quality '%s', format '%s', %zu pictures, %.1f kHz wide, %.1f s played\n",
           (int)r.v.kind, r.v.stationName.c_str(), r.v.callsign.c_str(), r.v.nowPlaying.c_str(), r.v.quality.c_str(), r.v.format.c_str(),
           r.v.pictures.size(), r.v.bandwidthHz / 1e3, r.tapped / 48000.0);
    return r;
}

int main(int argc, char** argv) {
    const double sec = argc > 1 ? std::atof(argv[1]) : 20;
    const std::vector<float> pcm = programme(sec);

    printf("1. KAAL-AM 1.8 with its block\n");
    {
        const Run r = receive(signal(pcm, 1e9));
        CHECK(r.v.kind == AutoKind::Music, "not received");
        CHECK(r.others == 0, "another receiver took the station %d times", r.others);
        CHECK(r.v.stationName == "Radio Amber" && r.v.nowPlaying == "Test tones", "the block's station text is not shown");
        CHECK(!r.v.pictures.empty(), "no picture");
        CHECK(r.v.quality.find("igital") != std::string::npos, "quality '%s' does not say digital", r.v.quality.c_str());
        CHECK(r.v.format == "AM + digital stereo" && std::fabs(r.v.bandwidthHz - kKaalAmDigitalWidthHz) < 1, "format / width");
        CHECK(r.tapped > (size_t)(sec * 0.4 * 48000), "too little sound played");
    }
    printf("2. the block cut out after %.0f s\n", 0.6 * sec);
    {
        const Run r = receive(signal(pcm, 0.6 * sec), 0.6 * sec);
        printf("  at the cut: station '%s', quality '%s'; %.1f s played after it\n", r.at.stationName.c_str(), r.at.quality.c_str(), r.tappedAfter / 48000.0);
        CHECK(r.at.stationName == "Radio Amber", "the block was not playing before the cut");
        CHECK(r.v.kind == AutoKind::Music, "the AM part is not received without the block");
        CHECK(r.others == 0, "another receiver took the station %d times", r.others);
        // the station keeps its name (learnt from the block) and the 1.8 width; the sound is the AM part, mono
        CHECK(r.v.stationName == "Radio Amber" && r.v.quality == "Mono" && std::fabs(r.v.bandwidthHz - kKaalAmDigitalWidthHz) < 1,
              "station '%s' quality '%s' width %.0f", r.v.stationName.c_str(), r.v.quality.c_str(), (double)r.v.bandwidthHz);
        CHECK(r.tappedAfter > (size_t)(sec * 0.3 * 48000), "the AM sound did not go on after the cut");
    }
    if (g_fail) { printf("%d FAILED\n", g_fail); return 1; }
    printf("OK\n");
    return 0;
}
