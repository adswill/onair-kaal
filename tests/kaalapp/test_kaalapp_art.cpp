// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Album art: the cover beside a song is transmitted and received for its service, and the next song replaces or removes it.
#undef NDEBUG
#include "kaalm_rx.h"
#include "kaalm_tx.h"
#include "picture_prep.h"
#include "dect2/kaalm/receiver.h"
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <thread>
using namespace kaalapp;

class Silence : public IAudioSource {
public:
    size_t read(float* x, size_t frames) override { for (size_t i = 0; i < frames * 2; i++) x[i] = 0; return frames; }
    int sampleRate() const override { return 48000; }
    int channels() const override { return 2; }
};

static KaalmPicture pic(int id, int owner) { KaalmPicture k; k.id = (uint16_t)id; k.owner = (uint8_t)owner; return k; }

int main() {
    // the receiver's list: the newest cover of a service wins over its fixed picture, "no cover" brings the fixed one back
    std::vector<KaalmPicture> list;
    addPicture(list, pic(1, 1), kContentJpeg);
    addPicture(list, pic(kCoverIdBit | 5, 1), kContentJpeg);
    assert(list[(size_t)pictureFor(list, 0)].id == (kCoverIdBit | 5));
    addPicture(list, pic(kCoverIdBit | 6, 2), kContentJpeg);
    addPicture(list, pic(kCoverIdBit | 7, 1), kContentJpeg);
    assert(list.size() == 3 && list[(size_t)pictureFor(list, 0)].id == (kCoverIdBit | 7) && list[(size_t)pictureFor(list, 1)].id == (kCoverIdBit | 6));
    addPicture(list, pic(kCoverIdBit | 8, 1), kContentNoCover);
    assert(list.size() == 2 && list[(size_t)pictureFor(list, 0)].id == 1);

    // over the air
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / ("kaal_art_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir);
    Bitmap bmp;
    bmp.w = bmp.h = 600;
    bmp.px.resize(600 * 600 * 4, 255);
    for (int y = 0; y < 600; y++)
        for (int x = 0; x < 600; x++) { uint8_t* p = &bmp.px[(size_t)(y * 600 + x) * 4]; p[0] = (uint8_t)(x / 3); p[1] = (uint8_t)(y / 3); p[2] = 90; }
    const std::vector<uint8_t> jpg = encodeJpeg(bmp, 85);
    { std::ofstream f(dir / "cover.jpg", std::ios::binary); f.write((const char*)jpg.data(), (std::streamsize)jpg.size()); }
    const std::string song = (dir / "song.mp3").string();
    { std::ofstream f(dir / "song.lrc"); f << "[00:01.00]Hello\n[00:05.00]over the air\n"; }

    KaalmTxConfig c;
    c.slot[0].source = std::make_shared<Silence>();
    c.slot[0].name = "Art";
    c.slot[0].songFn = [song] { return song; };
    c.slot[0].songNumberFn = [] { return 1; };
    c.meta.stationName = "Art";
    c.slot[0].guideFn = [song] {   // two songs coming up, with the cover beside them
        dect2::kaalm::GuideSchedule g;
        g.trackCount = 3;
        g.tracks.push_back({1, "Now", 200, 0, ""});
        g.tracks.push_back({2, "The first song coming up", 180, 100, song});
        g.tracks.push_back({3, "Another one", 150, 101, song});
        return g;
    };
    c.toWav = true;
    c.wavPath = (dir / "out.wav").string();
    c.seconds = 40;
    c.segmentSuperframes = 4;
    KaalmTxController ctl;
    std::string err;
    ctl.setFile({"programme.txt", std::vector<uint8_t>(900, 'p')});
    assert(ctl.start(c, err));
    while (ctl.running()) std::this_thread::sleep_for(std::chrono::milliseconds(50));

    std::ifstream f(c.wavPath, std::ios::binary);
    f.seekg(44);
    std::vector<float> x;
    for (int16_t s; f.read((char*)&s, 2);) x.push_back(s / 32768.f);
    dect2::kaalm::KaalmReceiver rx(c.profile);
    rx.selectSlot(0);
    for (size_t at = 0; at < x.size(); at += 8192) rx.feed(x.data() + at, std::min<size_t>(8192, x.size() - at));   // in blocks, as live reception does
    { std::vector<float> tail(48000 * 5, 0.f); rx.feed(tail.data(), tail.size()); }
    std::vector<KaalmPicture> got;
    bool gotFile = false;
    for (const auto& p : rx.pictures()) if (p.contentType == kContentFile) gotFile = p.title == "programme.txt" && p.data == std::vector<uint8_t>(900, 'p');
    assert(gotFile);
    Lyrics words;
    for (const auto& p : rx.pictures()) if (p.contentType == kContentLyrics) words = unpackLyrics(std::string(p.data.begin(), p.data.end()));
    assert(words.song == 1 && words.lines.size() == 2 && words.lines[1].text == "over the air");
    for (const auto& p : rx.pictures()) { KaalmPicture k = pic(p.id, p.owner); k.jpeg = p.data; addPicture(got, k, p.contentType); }
    const int shown = pictureFor(got, 0);
    assert(shown >= 0 && (got[(size_t)shown].id & kCoverIdBit) && got[(size_t)shown].owner == 1);
    Bitmap out;
    assert(decodeImage(got[(size_t)shown].jpeg.data(), got[(size_t)shown].jpeg.size(), out, err));
    printf("cover received: %zu bytes, %d x %d\n", got[(size_t)shown].jpeg.size(), out.w, out.h);
    std::vector<Thumb> thumbs;
    for (const auto& p : rx.pictures()) if (p.contentType == kContentThumbs && p.owner == 1) thumbs = unpackThumbs(p.data);
    assert(thumbs.size() == 2);
    const Thumb* t = thumbFor(thumbs, "The first song coming up");
    assert(t && thumbFor(thumbs, "Another one") && !thumbFor(thumbs, "Not in the list"));
    assert(decodeImage(t->jpeg.data(), t->jpeg.size(), out, err) && out.w == kThumbSide && out.h == kThumbSide);
    printf("small covers received: %zu songs, %zu bytes each\n", thumbs.size(), t->jpeg.size());
    f.close();   // Windows does not delete an open file
    fs::remove_all(dir);
    puts("OK");
}
