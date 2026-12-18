// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// The station's alert (alert.h): the record round trip, KAAL-M over the air (it arrives within seconds, ahead of a picture, and its end
// arrives too), and KAAN stereo's alert packets.
#undef NDEBUG
#include "alert.h"
#include "kaan_data.h"
#include "kaalm_rx.h"
#include "kaalm_tx.h"
#include "picture_prep.h"
#include <cassert>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <thread>
using namespace kaalapp;
namespace fs = std::filesystem;

class Silence : public IAudioSource {
public:
    size_t read(float* x, size_t frames) override { for (size_t i = 0; i < frames * 2; i++) x[i] = 0; return frames; }
    int sampleRate() const override { return 48000; }
    int channels() const override { return 2; }
};

static Alert newest(const std::vector<dect2::kaalm::Picture>& pics, int& n) {
    Alert a; n = 0;
    for (const auto& p : pics) if (p.contentType == kContentAlert) { a = parseAlert(std::string(p.data.begin(), p.data.end())); n++; }
    return a;
}

int main() {
    {   // 1. the record
        const Alert a{AlertKind::Traffic, "Crash on the A1 near Vilnius,\nall lanes closed"};
        const Alert b = parseAlert(packAlert(a) + "future=1\n");
        assert(b.kind == AlertKind::Traffic && b.text == "Crash on the A1 near Vilnius, all lanes closed");
        assert(!parseAlert("kind=volcano\ntext=x\n").active() && parseAlert("kind=volcano\ntext=x\n").text.empty());
        assert(!parseAlert(packAlert(Alert())).active());
        std::string longText(150, 'a'); longText += "\xC5\xA1";   // 150 + one two-byte letter at the edge ...
        longText += std::string(60, 'b');
        const std::string cut = alertText(longText);
        assert(cut.size() <= kAlertTextMax && cut.size() >= kAlertTextMax - 1 && (((uint8_t)cut.back() & 0xC0) != 0xC0));
        for (int k = 0; k <= 4; k++) assert(alertKindFromKey(alertKindKey((AlertKind)k)) == (AlertKind)k);
    }
    {   // 2. KAAN stereo: at once, every third packet while it lasts, then its end
        KaanDataSender s; KaanDataReceiver r;
        s.set("Radio", "LY1", "Song", 0, {});
        for (int i = 0; i < 7; i++) r.take(s.next());
        assert(!r.alert.active());
        s.setAlert({AlertKind::Emergency, "Storm: stay inside"});
        auto p = s.next();
        assert(p[0] == kKaanPacketAlert && r.take(p) && r.alert.kind == AlertKind::Emergency && r.alert.text == "Storm: stay inside");
        int alerts = 0;
        for (int i = 0; i < 30; i++) if (s.next()[0] == kKaanPacketAlert) alerts++;
        assert(alerts == 10);
        r.reset(); for (int i = 0; i < 3; i++) r.take(s.next());   // tuned in later: it has it within three packets
        assert(r.alert.kind == AlertKind::Emergency);
        s.setAlert(Alert());
        p = s.next();
        assert(p[0] == kKaanPacketAlert && r.take(p) && !r.alert.active());
        assert(!r.take({kKaanPacketAlert, 9, 'x'}));
    }
    {   // 3. KAAL-M: on air within seconds, ahead of a large picture; the end is sent as well
        const fs::path dir = fs::temp_directory_path() / ("kaal_alert_test_" + std::to_string((long)std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(dir);
        Bitmap b; b.w = 320; b.h = 240; b.px.resize(320 * 240 * 4);
        for (size_t i = 0; i < b.px.size(); i++) b.px[i] = (uint8_t)((i * 2654435761u) >> 24);   // noise: a large picture
        const std::vector<uint8_t> jpg = encodeJpeg(b, 90);
        { std::ofstream f(dir / "p.jpg", std::ios::binary); f.write((const char*)jpg.data(), (std::streamsize)jpg.size()); }
        PictureSet set; set.targetBytes = kPicMaxTarget; std::string err;
        assert(set.add((dir / "p.jpg").string(), err));
        KaalmTxConfig c;
        c.slot[0].source = std::make_shared<Silence>();
        c.slot[0].name = "Alerts";
        c.meta.stationName = "Alerts";
        c.toWav = true;
        c.wavPath = (dir / "out.wav").string();
        c.seconds = 30;
        c.segmentSuperframes = 2;
        KaalmTxController ctl;
        ctl.setPictures(set);
        ctl.setAlert({AlertKind::Weather, "Sandstorm until 18:00"});
        assert(ctl.alert().kind == AlertKind::Weather);
        c.beforeSegment = [&ctl](double t) { if (t >= 15) ctl.setAlert(Alert()); };   // ended half way
        assert(ctl.start(c, err));
        while (ctl.running()) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        std::ifstream f(c.wavPath, std::ios::binary);
        f.seekg(44);
        std::vector<float> x;
        for (int16_t s; f.read((char*)&s, 2);) x.push_back(s / 32768.f);
        f.close();
        fs::remove_all(dir);
        dect2::kaalm::KaalmReceiver rx(c.profile);
        rx.selectSlot(0);
        double at = -1, endAt = -1; int n = 0;
        Alert first;
        for (size_t i = 0; i < x.size(); i += 9600) {
            rx.feed(x.data() + i, std::min<size_t>(9600, x.size() - i));
            const Alert a = newest(rx.pictures(), n);
            if (at < 0 && a.active()) { at = (double)i / 48000; first = a; }
            if (at >= 0 && endAt < 0 && n >= 2 && !a.active()) endAt = (double)i / 48000;
        }
        bool pictureCame = false;
        for (const auto& p : rx.pictures()) if (p.contentType == kContentJpeg && p.data == set.items[0].jpeg) pictureCame = true;
        printf("KAAL-M: the alert after %.1f s ('%s: %s'), its end after %.1f s (sent at 15 s), picture of %zu bytes %s\n", at, alertKindName(first.kind), first.text.c_str(), endAt,
               set.items[0].jpeg.size(), pictureCame ? "received" : "not yet");
        assert(at >= 0 && at < 8 && first.kind == AlertKind::Weather && first.text == "Sandstorm until 18:00");
        assert(endAt > 15 && endAt < 24);
    }
    puts("OK");
}
