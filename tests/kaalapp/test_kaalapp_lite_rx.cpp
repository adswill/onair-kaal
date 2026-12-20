// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KAAL-Lite 2 receiving side (LiteLane): an over built straight with lite::Modulator (KAVA voice of a synthetic vowel, callsign and text in the side
// bytes, end flag) is fed in 480-sample pieces at real-time pace on a simulated clock. Checks: every frame is scheduled for the speaker within 45 ms
// of the arrival of its last sample and the frames follow each other without a gap, callsign and text arrive, one over, a corrupted frame is
// concealed (no gap), and a receiver that joins in the middle of an over locks within a second.
#include "lite_lane.h"
#include "lite_tx.h"
#include "dect2/narrow/lite.h"
#include "kava.h"
#include <cmath>
#include <cstdio>
#include <random>
using namespace kaalapp;
using namespace dect2::narrow;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)

constexpr int kFrames = 20;                 // 3.2 s of voice: three sync pairs inside
static const std::string kMsg = std::string("KAAL1") + kLiteSep + "hello";

struct Over {
    std::vector<cf> x;
    std::vector<size_t> end;                // sample index where each frame ends
    std::vector<size_t> begin;              // ... and starts (its sync pair, if any, is before it)
};

static Over build(bool far) {
    kava_voice_config vc; kava_voice_config_init(&vc);
    vc.sample_rate = 8000; vc.frame_ms = 40; vc.profile = far ? KAVA_VOICE_K1_2 : KAVA_VOICE_K2_4; vc.dtx = 0;
    kava_voice_encoder* enc = kava_voice_encoder_create(&vc);
    const int fb = far ? lite::kFarBytes : lite::kClearBytes;
    std::vector<int16_t> pcm(320);
    lite::Modulator mod;
    Over o;
    o.x = mod.start(far);
    size_t t = 0;
    for (int i = 0; i < kFrames; i++) {
        lite::Frame f;
        f.voice = true; f.end = i == kFrames - 1; f.seq = (uint8_t)(i & 63); f.side = lite::sideByte(kMsg, 3, f.seq);
        for (int k = 0; k < lite::kVoicePerFrame; k++) {
            for (int j = 0; j < 320; j++) {
                const double s = (double)(t++) / 8000, f0 = 120 + 20 * std::sin(2 * M_PI * 2 * s);
                double v = 0;
                for (int h = 1; h < 12; h++) v += std::sin(2 * M_PI * f0 * h * s) / h * (1.0 + 2.0 * std::exp(-std::pow((f0 * h - 700) / 200, 2)));
                pcm[(size_t)j] = (int16_t)(6000 * v * (0.6 + 0.4 * std::sin(2 * M_PI * 3 * s)));
            }
            uint8_t b[64]; size_t len = 0;
            kava_voice_encode(enc, pcm.data(), b, sizeof b, &len);
            f.data.insert(f.data.end(), b, b + fb);
        }
        const size_t before = o.x.size();
        const std::vector<cf> y = mod.frame(f);
        o.x.insert(o.x.end(), y.begin(), y.end());
        o.begin.push_back(before + (y.size() > (size_t)lite::kFrameSamples ? y.size() - (size_t)lite::kFrameSamples : 0));
        o.end.push_back(o.x.size());
    }
    const std::vector<cf> y = mod.finish();
    o.x.insert(o.x.end(), y.begin(), y.end());
    kava_voice_encoder_destroy(enc);
    return o;
}

struct Run {
    std::vector<double> at, arrive;         // per scheduled frame: play-at time, clock time the frame's last sample had arrived
    std::vector<bool> first;
    std::vector<int16_t> voice;
    LiteView view;
    double firstFed = 0;                    // clock time of the first sample given
};

// feeds x[from..] in 480-sample pieces; the clock = the arrival time of the piece (real-time pace)
static Run feedOver(const std::vector<cf>& x, size_t from, double leadSec = 0.2) {
    Run r;
    LiteLane lane;
    double clk = 0;
    lane.setClock([&] { return clk; });
    lane.configure(48000);
    lane.keepVoice(true);
    lane.setPlayHook([&](double at, size_t n, bool first) {
        (void)n;
        r.at.push_back(at); r.first.push_back(first);
        r.arrive.push_back(clk);
    });
    std::vector<cf> z((size_t)(leadSec * 48000), cf(0, 0));
    z.insert(z.end(), x.begin() + (long)from, x.end());
    z.resize(z.size() + 48000, cf(0, 0));
    for (size_t at = 0; at + 480 <= z.size(); at += 480) {
        clk = (double)(at + 480) / 48000.0;
        lane.feed(&z[at], 480);
    }
    r.voice = lane.takeVoice();
    r.view = lane.view();
    return r;
}

int main() {
    for (const bool far : {true, false}) {
        const char* nm = far ? "far" : "clear";
        const Over o = build(far);
        std::vector<size_t> end;               // in the fed stream (0.2 s of lead in front)
        for (size_t e : o.end) end.push_back(e + 9600);
        // 1. a clean over: scheduled at once, no gaps, message, one over
        {
            const Run r = feedOver(o.x, 0);
            CHECK(r.at.size() == (size_t)kFrames, "%s: %zu frames scheduled, expected %d", nm, r.at.size(), kFrames);
            // The jitter buffer is 20 ms for the first frame. A frame holds 160 ms of voice but takes 153.3 ms on air (the sync pair every 6th frame
            // gives the 38 ms back), so the sound's lead over the arrival grows by 6.7 ms per frame up to 40 ms more: later frames are due up to 20 + 33 + 40 ms, never earlier than the first.
            double worst = 0;
            for (size_t i = 0; i < r.at.size() && i < end.size(); i++) {
                const double d = r.at[i] - (double)end[i] / 48000.0;
                worst = std::max(worst, d);
                CHECK(r.at[i] - r.arrive[i] >= 0.0199, "%s: frame %zu is due only %.1f ms after it was heard (the jitter buffer is 20 ms)", nm, i, (r.at[i] - r.arrive[i]) * 1000);
                if (i + 1 < r.at.size()) CHECK(std::fabs(r.at[i + 1] - (r.at[i] + 0.160)) < 1e-6 || r.at[i + 1] > r.at[i] + 0.160, "%s: frame %zu starts %.1f ms after the one before ended (gap or overlap)", nm, i + 1, (r.at[i + 1] - r.at[i] - 0.160) * 1000);
            }
            std::printf("%s: worst play-at delay after the last sample %.1f ms, first frame %.1f ms\n", nm, worst * 1000, r.at.empty() ? 0 : (r.at[0] - (double)end[0] / 48000.0) * 1000);
            CHECK(r.at[0] - r.arrive[0] <= 0.0251 && r.at[0] - r.arrive[0] >= 0.0199, "%s: first frame due %.1f ms after it was heard", nm, (r.at[0] - r.arrive[0]) * 1000);
            CHECK(worst <= 0.090, "%s: a frame was scheduled %.1f ms after its last sample", nm, worst * 1000);
            CHECK(r.view.overs == 1, "%s: overs %d", nm, r.view.overs);
            CHECK(r.view.callsign == "KAAL1", "%s: callsign '%s'", nm, r.view.callsign.c_str());
            CHECK(r.view.text == "hello", "%s: text '%s'", nm, r.view.text.c_str());
            CHECK(r.view.speed == (far ? "Far" : "Clear"), "%s: speed '%s'", nm, r.view.speed.c_str());
            CHECK(r.voice.size() == (size_t)kFrames * 1280, "%s: %zu voice samples", nm, r.voice.size());
            float pk = 0; for (int16_t s : r.voice) pk = std::max(pk, std::fabs(s / 32768.f));
            CHECK(pk > 0.05f, "%s: the voice is silent (peak %.3f)", nm, pk);
            CHECK(r.first.size() && r.first[0], "%s: first frame not marked", nm);
        }
        // 2. a corrupted frame (8) is concealed: still 1280 samples of sound for it, the frames after it keep their times, still one over
        {
            std::vector<cf> x = o.x;
            std::mt19937 g(5);
            std::normal_distribution<float> nd(0.f, 1.f);
            for (size_t i = o.begin[8]; i < o.end[8]; i++) x[i] = cf(nd(g), nd(g)) * 3.f;
            const Run r = feedOver(x, 0);
            CHECK(r.at.size() == (size_t)kFrames, "%s: bad frame: %zu frames scheduled, expected %d", nm, r.at.size(), kFrames);
            CHECK(r.voice.size() == (size_t)kFrames * 1280, "%s: bad frame: %zu voice samples (a gap)", nm, r.voice.size());
            for (size_t i = 1; i < r.at.size(); i++) CHECK(r.at[i] >= r.at[i - 1] + 0.160 - 1e-6, "%s: bad frame: overlap at %zu", nm, i);
            CHECK(r.view.overs == 1, "%s: bad frame: overs %d", nm, r.view.overs);
        }
        // 3. late join: the signal heard from the middle of frame 2; locks at the sync pair before frame 6, within 1 s of that pair
        {
            const size_t from = o.begin[2] + 3000;
            const Run r = feedOver(o.x, from);
            CHECK(r.view.overs == 1, "%s: late join: overs %d", nm, r.view.overs);
            CHECK(!r.at.empty(), "%s: late join: never locked", nm);
            if (!r.at.empty()) {
                const double lockedAt = r.at[0] - 0.020;          // the first frame is scheduled at arrival + 20 ms
                const double syncAt = (double)(o.begin[6] - from + 9600) / 48000.0;   // where the pair before frame 6 starts (about)
                std::printf("%s: late join: first sound %.0f ms after the pair before frame 6 began\n", nm, (lockedAt - syncAt) * 1000);
                CHECK(lockedAt - syncAt < 1.0, "%s: late join took %.0f ms", nm, (lockedAt - syncAt) * 1000);
            }
        }
    }
    std::printf(fails ? "FAILED\n" : "OK\n");
    return fails ? 1 : 0;
}
