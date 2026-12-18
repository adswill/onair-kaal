// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The slideshow: the station's logo and its slides go over the air, the receiver keeps them apart, and each service shows its cover or own
// picture first, then its own slides, then the station's, each for the time the station chose.
#undef NDEBUG
#include "kaalm_rx.h"
#include "kaalm_tx.h"
#include "picture_prep.h"
#include "picture_settings.h"
#include "dect2/kaalm/receiver.h"
#include <cassert>
#include <chrono>
#include <cstdio>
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

static KaalmPicture pic(int id, int owner) { KaalmPicture k; k.id = (uint16_t)id; k.owner = owner; return k; }

int main() {
    // the display time in 4 bits
    assert(slideSecondsFrom(slideSecondsCode(8)) == 8 && slideSecondsFrom(slideSecondsCode(60)) == 60 && slideSecondsFrom(slideSecondsCode(1)) == 4);
    assert(slideSecondsFrom(slideSecondsCode(999)) == 60 && slideSecondsFrom(0) == kSlideDefaultSeconds);

    // the receiver's list: slides are never the logo or a service's own picture
    {
        std::vector<KaalmPicture> l;
        addPicture(l, pic(1, 0), kContentJpeg);                // the logo
        addPicture(l, pic(2, 0), kContentSlide);
        addPicture(l, pic(3, 2), kContentSlide);               // for service 2
        addPicture(l, pic(kCoverIdBit | 4, 1), kContentJpeg);  // service 1's song cover
        assert(l.size() == 4 && l[0].id == (kCoverIdBit | 4) && !l[0].slide && !l[1].slide && l[2].slide && l[3].slide);
        assert(pictureFor(l, 0) == 0 && l[(size_t)pictureFor(l, 1)].id == 1);   // the cover went first in the list
        const std::vector<int> a = slideshowFor(l, 0), b = slideshowFor(l, 1), c = slideshowFor(l, 2);
        assert(a.size() == 2 && l[(size_t)a[0]].id == (kCoverIdBit | 4) && l[(size_t)a[1]].id == 2);   // cover, then the station's slide
        assert(b.size() == 2 && l[(size_t)b[0]].id == 3 && l[(size_t)b[1]].id == 2);                    // its own slide first
        assert(c.size() == 1 && l[(size_t)c[0]].id == 2);
    }

    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / ("kaal_slides_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir);
    std::vector<std::string> files;
    for (int n = 0; n < 3; n++) {
        Bitmap bmp;
        bmp.w = 400; bmp.h = 300;
        bmp.px.resize((size_t)bmp.w * bmp.h * 4, 255);
        for (int y = 0; y < bmp.h; y++)
            for (int x = 0; x < bmp.w; x++) { uint8_t* p = &bmp.px[(size_t)(y * bmp.w + x) * 4]; p[0] = (uint8_t)(n * 80); p[1] = (uint8_t)(y / 2); p[2] = (uint8_t)(x / 2); }
        const std::vector<uint8_t> jpg = encodeJpeg(bmp, 80);
        files.push_back((dir / ("p" + std::to_string(n) + ".jpg")).string());
        std::ofstream f(files.back(), std::ios::binary);
        f.write((const char*)jpg.data(), (std::streamsize)jpg.size());
    }
    PictureSet set;
    set.targetBytes = kPicMinTarget;
    set.slideSeconds = 8;
    std::string err;
    for (const auto& f : files) assert(set.add(f, err));
    set.items[2].owner = 1;   // the last slide is service 1's own
    assert(set.hasLogo() && set.logoIndex == 0);
    {   // the display time is kept with the pictures
        PictureSet r = parsePictureSet(pictureSetText(set));
        assert(r.slideSeconds == 8 && r.items.size() == 3);
        r.slideSeconds = 13; r.sanitize();
        assert(r.slideSeconds == 12);
    }

    KaalmTxConfig c;
    c.slot[0].source = std::make_shared<Silence>();
    c.slot[0].name = "Slides";
    c.meta.stationName = "Slides";
    c.toWav = true;
    c.wavPath = (dir / "out.wav").string();
    c.seconds = 75;   // three pictures of about 3 kB take about a minute together
    c.segmentSuperframes = 4;
    KaalmTxController ctl;
    ctl.setPictures(set);
    assert(ctl.start(c, err));
    while (ctl.running()) std::this_thread::sleep_for(std::chrono::milliseconds(50));

    std::ifstream f(c.wavPath, std::ios::binary);
    f.seekg(44);
    std::vector<float> x;
    for (int16_t s; f.read((char*)&s, 2);) x.push_back(s / 32768.f);
    f.close();
    dect2::kaalm::KaalmReceiver rx(c.profile);
    rx.selectSlot(0);
    for (size_t at = 0; at < x.size(); at += 8192) rx.feed(x.data() + at, std::min<size_t>(8192, x.size() - at));
    { std::vector<float> tail(48000 * 5, 0.f); rx.feed(tail.data(), tail.size()); }
    std::vector<KaalmPicture> got;
    for (const auto& p : rx.pictures()) {
        KaalmPicture k = pic(p.id, p.owner); k.jpeg = p.data; k.seconds = slideSecondsFrom(p.displaySeconds);
        addPicture(got, k, p.contentType);
    }
    printf("received %zu pictures from %.1f s of signal (sent %zu + %zu + %zu bytes)\n", got.size(), x.size() / 48000.0, set.items[0].jpeg.size(), set.items[1].jpeg.size(), set.items[2].jpeg.size());
    assert(got.size() == 3);
    const int logo = pictureFor(got, 1);   // no own picture: the station's logo
    assert(logo >= 0 && !got[(size_t)logo].slide && got[(size_t)logo].owner == 0 && got[(size_t)logo].jpeg == set.items[0].jpeg);
    const std::vector<int> one = slideshowFor(got, 0), two = slideshowFor(got, 1);
    assert(one.size() == 2 && got[(size_t)one[0]].jpeg == set.items[2].jpeg && got[(size_t)one[1]].jpeg == set.items[1].jpeg);
    assert(two.size() == 1 && got[(size_t)two[0]].jpeg == set.items[1].jpeg);
    for (int i : one) assert(got[(size_t)i].slide && got[(size_t)i].seconds == 8);
    fs::remove_all(dir);
    puts("OK");
}
