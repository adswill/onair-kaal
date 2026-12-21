// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// KAVL (kavl/) in the app build: packets -> muxer -> frames -> pulse shaping -> IQ at 4 samples per symbol and at another sample rate -> KAVL receiver
// -> demuxer. Every packet must come back with nothing lost. Needs no ffmpeg and no codec.
#include "kavl/kavl_av.h"
#include "kava_sound.h"
#include <cmath>
#include "kavl/kavl_phy.h"
#include "kavl/kavl_resampler.h"
#include "kavl/kavl_rx.h"
#include <algorithm>
#include <cstdio>
#include <vector>

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)

static std::vector<kavl::cf> modulate(int profile, const std::vector<kavl::av::Packet>& pk, double outRate) {
    const kavl::VideoProfile& vp = kavl::videoProfile(profile);
    const kavl::Modcod& mc = *kavl::modcod(vp.modcod);
    kavl::av::Muxer mux(mc, 0);
    for (const auto& p : pk) mux.push(p);
    std::vector<std::vector<kavl::cf>> frames;
    int seq = 0;
    while (mux.pending() || frames.empty()) {
        kavl::Header h;
        h.modcod = mc.id;
        h.seq = seq++;
        const auto pay = mux.takeFrame(true);
        frames.push_back(kavl::frameSymbols(mc, h, pay.data()));
    }
    for (int i = 0; i < 3; i++) {   // padding frames after the last one (the receiver needs the signal to run on)
        kavl::Header h;
        h.modcod = mc.id;
        h.seq = seq++;
        const auto pay = mux.takeFrame(true);
        frames.push_back(kavl::frameSymbols(mc, h, pay.data()));
    }
    std::vector<kavl::cf> sym;
    for (auto& f : frames) sym.insert(sym.end(), f.begin(), f.end());
    const auto shaped = kavl::Transmitter::shape(sym);
    const double r4 = kavl::kSps * vp.symRate;
    if (std::abs(outRate - r4) < 0.5) return shaped;
    kavl::Resampler up;
    up.configure(r4, outRate);
    std::vector<kavl::cf> out;
    up.process(shaped.data(), shaped.size(), out);
    return out;
}

static void loop(int profile, double rateFactor) {
    const kavl::VideoProfile& vp = kavl::videoProfile(profile);
    std::vector<kavl::av::Packet> pk;
    uint32_t s = 12345;
    for (int i = 0; i < 6; i++) {
        kavl::av::Packet p;
        p.type = kavl::av::kVideo;
        p.ptsMs = (uint32_t)(i * 300);
        p.key = i == 0;
        for (int k = 0; k < 2500; k++) { s = s * 1664525u + 1013904223u; p.data.push_back((uint8_t)(s >> 24)); }
        pk.push_back(p);
    }
    const double rate = kavl::kSps * vp.symRate * rateFactor;
    const auto iq = modulate(profile, pk, rate);
    kavl::Receiver::Options o;
    o.symRate = vp.symRate;
    o.layout = kavl::layoutOfModcod(vp.modcod);
    o.inRate = rate;
    kavl::Receiver rx(o);
    kavl::av::Demuxer dm;
    int frames = 0, bad = 0;
    for (size_t at = 0; at < iq.size(); at += 20000)
        for (auto& f : rx.push(iq.data() + at, std::min<size_t>(20000, iq.size() - at))) {
            frames++;
            for (auto& b : f.blocks) bad += !b.ok;
            dm.pushFrame(f);
        }
    dm.flush();
    const auto got = dm.take();
    size_t video = 0;
    for (auto& p : got) video += p.type == kavl::av::kVideo;
    CHECK(frames > 0 && bad == 0, "profile %d x%.1f: %d frames, %d bad code words", profile, rateFactor, frames, bad);
    CHECK(dm.stats().lost == 0, "profile %d x%.1f: %ld code words lost", profile, rateFactor, dm.stats().lost);
    CHECK(video == pk.size(), "profile %d x%.1f: %zu of %zu video packets", profile, rateFactor, video, pk.size());
}

// The end of a KAVA stream: Decoder::finish gives the sound the last packets still hold, so the last second of a file arrives.
static void kavaTail() {
    if (!kavasound::available()) { std::printf("kava tail: skipped (no KAVA library)\n"); return; }
    const int kbit = 32, frames = 48000 * 8;
    std::vector<float> pcm(static_cast<size_t>(frames) * 2);
    for (int i = 0; i < frames; i++) pcm[static_cast<size_t>(2 * i)] = pcm[static_cast<size_t>(2 * i + 1)] = 0.3f * std::sin(0.05f * static_cast<float>(i));
    kavasound::Encoder enc(kbit);
    enc.push(pcm.data(), pcm.size() / 2);
    enc.finish();
    const auto pk = enc.take();
    kavasound::Decoder dec(kbit);
    size_t got = 0;
    for (const auto& p : pk)
        for (auto& c : dec.decode(p)) got += c.pcm.size() / 2;
    const size_t before = got;
    for (auto& c : dec.finish()) got += c.pcm.size() / 2;
    CHECK(got > before, "kava tail: finish gave no sound (%zu frames)", got);
    CHECK(got + 48000 / 2 >= static_cast<size_t>(frames), "kava tail: %zu of %d frames arrived, the last second is missing", got, frames);
}

int main() {
    kavaTail();
    loop(9, 1.0);
    loop(9, 2.5);   // another sample rate than 4 x the symbol rate
    std::printf(fails ? "kavl_core: FAILED\n" : "kavl_core: ok\n");
    return fails ? 1 : 0;
}
