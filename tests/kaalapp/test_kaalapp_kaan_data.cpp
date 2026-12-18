// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KAAN stereo's data (app/kaalapp/kaan_data.cpp): the station's name, the song and a small picture are cut into packets and put back
// together, a new song goes out first, and over the air (with noise and off tune) all of it arrives next to the sound.
#include "auto_rx.h"
#include "kaan_data.h"
#include "kaan_wide.h"
#include "picture_prep.h"
#include "dect2/dsp/dsp_compat.h"
#include <cmath>
#include <cstdio>
#include <kaan/stereo.h>
#include <random>

using namespace kaalapp;
using cf = std::complex<float>;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)

static std::vector<uint8_t> testImage(int w, int h, bool busy) {
    Bitmap b; b.w = w; b.h = h; b.px.resize((size_t)w * (size_t)h * 4);
    std::mt19937 g(1);
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        uint8_t* p = &b.px[((size_t)y * (size_t)w + (size_t)x) * 4];
        p[0] = (uint8_t)(x * 255 / w); p[1] = (uint8_t)(y * 255 / h); p[2] = busy ? (uint8_t)(g() & 255) : 128; p[3] = 255;
    }
    return encodeJpeg(b, 90);
}

int main() {
    {   // 1. made small: 160 x 120, at most 2.4 kB, even from a large busy picture
        const std::vector<uint8_t> big = testImage(1200, 900, true), j = kaanPicture(big);
        int w = 0, h = 0; uint8_t* px = decodeReceived(j.data(), j.size(), w, h);
        std::printf("picture: %zu bytes -> %zu bytes, %d x %d\n", big.size(), j.size(), w, h);
        CHECK(!j.empty() && j.size() <= (size_t)kKaanPicBytes && w == kKaanPicW && h == kKaanPicH, "picture %zu bytes, %d x %d", j.size(), w, h);
        if (px) freeDecoded(px);
        CHECK(kaanPicture({1, 2, 3}).empty(), "not a picture, yet something came out");
    }
    {   // 2. packets: everything put back together, in any order of tuning in; a new song first
        const std::vector<uint8_t> pic = kaanPicture(testImage(640, 480, true));
        KaanDataSender s; s.set("Radio Test", "LY1TST", "Artist - Song", 7, pic);
        KaanDataReceiver r;
        for (int i = 0; i < 9; i++) s.next();   // tuned in late, in the middle of the picture
        int n = 0;
        while (n < 200 && (r.picture.empty() || r.name.empty() || r.song.empty())) { const auto p = s.next(); CHECK(p.size() <= 255, "packet of %zu bytes", p.size()); r.take(p); n++; }
        std::printf("packets: all of it after %d packets\n", n);
        CHECK(r.name == "Radio Test" && r.callsign == "LY1TST" && r.song == "Artist - Song", "got '%s' '%s' '%s'", r.name.c_str(), r.callsign.c_str(), r.song.c_str());
        CHECK(r.picture == pic && r.pictureSeq == 1, "picture %zu bytes of %zu, seq %llu", r.picture.size(), pic.size(), (unsigned long long)r.pictureSeq);
        s.set("Radio Test", "LY1TST", "Next - One", 7, pic);
        const auto first = s.next();
        CHECK(!first.empty() && first[0] == kKaanPacketSong && std::string(first.begin() + 1, first.end()) == "Next - One", "a new song does not go first");
        const std::vector<uint8_t> other = kaanPicture(testImage(300, 200, false));
        s.set("Radio Test", "LY1TST", "Next - One", 8, other);
        for (int i = 0; i < 100 && r.pictureSeq < 2; i++) r.take(s.next());
        CHECK(r.picture == other && r.pictureSeq == 2, "the new picture did not replace the old one");
        CHECK(!r.take({}) && !r.take({9, 1, 2}) && !r.take({kKaanPacketPicture, 0, 1, 2, 5, 0}), "a broken packet was taken");
    }
    {   // 3. over the air: off tune, 25 dB of noise, music playing; the name and the song arrive within about 12 s, the picture (1.6 kB) within a minute
        const std::vector<uint8_t> pic = kaanPicture(testImage(320, 240, false));
        kaan::StereoModulator mod(dect2::fftSplit);
        KaanDataSender s; s.set("KAAN Test", "LY2KA", "Somebody - Something", 1, pic);
        const double R = kaan::kStereoFs;
        std::vector<cf> z;
        std::vector<float> lr(2 * 2048);
        double t = 0;
        while ((double)z.size() < 70 * R) {
            for (size_t i = 0; i < 2048; i++, t += 1 / R) { lr[2 * i] = 0.3f * (float)std::sin(6.283185 * 440 * t); lr[2 * i + 1] = 0.3f * (float)std::sin(6.283185 * 1250 * t); }
            while (mod.packetsWaiting() < 2) { const auto p = s.next(); if (!mod.sendPacket(p.data(), p.size())) break; }
            mod.process(lr.data(), 2048, z);
        }
        double p = 0; for (const cf& v : z) p += std::norm(v);
        const float sd = (float)std::sqrt(p / (double)z.size() * std::pow(10, -25 / 10.0) / 2);
        std::mt19937 g(3); std::normal_distribution<float> nd(0.f, sd);
        for (size_t i = 0; i < z.size(); i++) z[i] = z[i] * cf(std::polar(1.0, 6.283185307 * std::fmod(800.0 * (double)i / R, 1.0))) + cf(nd(g), nd(g));
        KaanWideDemodulator d; CHECK(d.configure(R), "configure");
        d.setListen(true);
        KaanDataReceiver r;
        std::vector<float> out; std::vector<uint8_t> pk;
        double nameAt = -1, picAt = -1;
        for (size_t i = 0; i < z.size(); i += 4096) {
            d.process(z.data() + i, std::min<size_t>(4096, z.size() - i), out);
            while (d.takePacket(pk)) r.take(pk);
            if (nameAt < 0 && !r.name.empty()) nameAt = (double)i / R;
            if (picAt < 0 && !r.picture.empty()) picAt = (double)i / R;
        }
        std::printf("over the air: '%s' '%s' '%s' (name after %.1f s), picture %zu of %zu bytes after %.1f s, %llu packets, SNR %.1f dB\n", r.name.c_str(), r.callsign.c_str(), r.song.c_str(), nameAt,
                    r.picture.size(), pic.size(), picAt, (unsigned long long)d.status().packets, d.status().snrDb);
        CHECK(r.name == "KAAN Test" && r.callsign == "LY2KA" && r.song == "Somebody - Something", "text did not arrive");
        CHECK(nameAt >= 0 && nameAt < 15, "the name took %.1f s", nameAt);
        CHECK(r.picture == pic && picAt < 65, "the picture: %zu of %zu bytes, after %.1f s", r.picture.size(), pic.size(), picAt);
        // 4. the app's receiver shows them
        AutoReceiver rx; rx.setSilent(true); rx.configure(R);
        AutoView v;
        for (size_t i = 0; i < z.size(); i += 5000) rx.feed(z.data() + i, std::min<size_t>(5000, z.size() - i));
        v = rx.view();
        std::printf("app: '%s' '%s' '%s', %zu picture(s)\n", v.stationName.c_str(), v.callsign.c_str(), v.nowPlaying.c_str(), v.pictures.size());
        CHECK(v.stationName == "KAAN Test" && v.callsign == "LY2KA" && v.nowPlaying == "Somebody - Something" && v.quality == "Stereo", "the app shows '%s' '%s' '%s'", v.stationName.c_str(), v.callsign.c_str(), v.nowPlaying.c_str());
        CHECK(v.pictures.size() == 1 && v.pictures[0].jpeg == pic, "the app shows %zu pictures", v.pictures.size());
    }
    std::printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    return fails ? 1 : 0;
}
