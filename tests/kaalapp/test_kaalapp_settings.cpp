// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// onair-kaal settings model: defaults, clamping, the settings file round trip and the request for the KAAL generator. Pure logic.
#include "settings.h"
#include "kaalm_tx_settings.h"
#include "dect2/kaal/kaal_txgen.h"
#include <cstdio>
#include <cstdlib>

static int fails = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

int main() {
    using namespace kaalapp;
    {   // defaults are the main app's KAAL panel defaults
        Settings s;
        CHECK(s.tx.frame == 4 && s.tx.bitrate == 16 && s.tx.v4Profile == 2 && s.tx.v4Voice == 1 && s.tx.beacon && s.tx.powerDbm == 10);
        CHECK(s.link.port == 7355 && s.link.host == "127.0.0.1");
    }
    {   // clamping as the panel does
        Settings s;
        s.tx.callsign = "ABCDEFGHIJKLMN"; s.tx.grid = "KO26abcd"; s.tx.text = std::string(150, 'x');
        s.tx.lat = 123; s.tx.lon = -400; s.tx.powerDbm = 200; s.tx.bitrate = 20; s.tx.frame = 9; s.tx.v4Profile = 0; s.tx.v4Voice = 7;
        s.link.port = 70000; s.link.sampleRateHz = 100; s.uiScalePercent = 10;
        s.sanitize();
        CHECK(s.tx.callsign.size() == 9 && s.tx.grid.size() == 6 && s.tx.text.size() == 100);
        CHECK(s.tx.lat == 90 && s.tx.lon == -180 && s.tx.powerDbm == 87.5);
        CHECK(s.tx.bitrate == 16 && s.tx.frame == 4 && s.tx.v4Profile == 1 && s.tx.v4Voice == 4);
        CHECK(s.link.port == 65535 && s.link.sampleRateHz == 48000 && s.uiScalePercent == 75);
    }
    {   // file round trip, unknown keys and bad numbers
        Settings s;
        s.tx.callsign = "A1BC"; s.tx.grid = "KO26ab"; s.tx.text = "hello"; s.tx.lat = 25.2; s.tx.lon = 55.27; s.tx.powerDbm = 20.5;
        s.tx.beacon = false; s.tx.frame = 3; s.tx.bitrate = 24; s.tx.audioSrc = 1; s.tx.audioFile = "/tmp/a b.wav";
        s.link.host = "192.168.1.5"; s.link.port = 7400; s.link.sampleRateHz = 96000; s.uiScalePercent = 125;
        const Settings b = Settings::parse(s.text());
        CHECK(b.text() == s.text());
        CHECK(b.tx.audioFile == "/tmp/a b.wav" && b.link.port == 7400 && b.tx.frame == 3 && !b.tx.beacon);
        Settings m;   // the KAAL-M slots are kept apart from today's KAAL slots
        m.kaalmSlots[1].serviceName = "Jazz"; m.kaalmSlots[1].useFileName = true; m.kaalmSlots[1].tracks = {"/m/a.mp3", "/m/b.flac"};
        m.slots[1].serviceName = "Old";
        const Settings mb = Settings::parse(m.text());
        CHECK(mb.kaalmSlots[1].serviceName == "Jazz" && mb.kaalmSlots[1].useFileName && mb.kaalmSlots[1].tracks.size() == 2);
        CHECK(mb.slots[1].serviceName == "Old" && mb.slots[1].tracks.empty() && mb.kaalmSlots[0].tracks.empty());
        const Settings c = Settings::parse("port=abc\nnonsense\nfoo=1\nbitrate=32\r\n");
        CHECK(c.link.port == 7355 && c.tx.bitrate == 32);
    }
    {   // receive tuning: range per mode and the file round trip
        Settings s;
        double lo, hi;
        s.rx.range(lo, hi);
        CHECK(lo == 24.0 && hi == 1766.0);
        s.rx.directSampling = 2; s.rx.range(lo, hi);
        CHECK(lo == 0.1 && hi == 28.8);
        s.rx.directSampling = 0; s.rx.upconverterMhz = 100; s.rx.range(lo, hi);
        CHECK(lo == 0.01 && hi == 1666.0);
        s.rx.directSampling = 1; s.rx.upconverterMhz = 125;
        const Settings b = Settings::parse(s.text());
        CHECK(b.rx.directSampling == 1 && b.rx.upconverterMhz == 125);
        for (int t = 0; t < 4; t++) { Settings q; q.serviceThemes = t; CHECK(Settings::parse(q.text()).serviceThemes == t); }   // the listener's "Service themes"
        CHECK(Settings::parse("servicethemes=9\n").serviceThemes == 0 && Settings::parse("uiscale=100\n").serviceThemes == 0);
        Settings w; w.rx.directSampling = 7; w.rx.upconverterMhz = -3; w.sanitize();
        CHECK(w.rx.directSampling == 2 && w.rx.upconverterMhz == 0);
        Settings k; k.rx.kamsOffsetHz = -750; CHECK(Settings::parse(k.text()).rx.kamsOffsetHz == -750);   // KAMS: where the receiver looks
        k.rx.kamsOffsetHz = 99999; k.sanitize(); CHECK(k.rx.kamsOffsetHz == 20000);
        KaalmTxSettings t; t.kind = 8; t.kamsProfile = 2; t.kamsOffsetHz = 1500; t.kamsCall = "LY1KA";
        const KaalmTxSettings tb = KaalmTxSettings::parse(t.text());
        CHECK(tb.kind == 8 && tb.kamsProfile == 2 && tb.kamsOffsetHz == 1500 && tb.kamsCall == "LY1KA");
        t.kind = 99; t.kamsProfile = 9; CHECK(KaalmTxSettings::parse("kind=99\nkamsProfile=9\nkamsOffsetHz=-9e9\n").kind == 17);   // the highest kind is KAAN-AM stereo
        t.kaanAmWidth = 16; CHECK(KaalmTxSettings::parse(t.text()).kaanAmWidth == 16 && KaalmTxSettings::parse("kaanAmWidth=11\n").kaanAmWidth == 9);
        k.rx.kaanAmWidth = 20; CHECK(Settings::parse(k.text()).rx.kaanAmWidth == 20 && Settings::parse("rxkaanam=11\n").rx.kaanAmWidth == 9);
        CHECK(Settings::parse("rxmode=16\n").rx.mode == 16 && Settings::parse("rxmode=99\n").rx.mode == 17);   // KAAN-AM stereo is the highest listen mode
        CHECK(KaalmTxSettings::parse("kind=10\n").kind == 10 && Settings::parse("rxmode=10\n").rx.mode == 10);   // KASA
        CHECK(KaalmTxSettings::parse("kind=11\n").kind == 11 && Settings::parse("rxmode=11\n").rx.mode == 11);   // KAAL-Lite
        CHECK(KaalmTxSettings::parse("kind=12\n").kind == 12 && Settings::parse("rxmode=12\n").rx.mode == 12);   // KACW
    }
    {   // the request the generator takes
        Settings s;
        dect2::TxRequest r; std::string err;
        CHECK(s.request(r, err));   // empty callsign and grid: the demo identity
        CHECK(r.modeId == "kaal" && r.o("kaal.frame", 0) == 4 && r.o("kaal.bitrate", 0) == 16 && r.o("kaal.beacon", 0) == 1);
        s.tx.grid = "not a grid";
        CHECK(!s.request(r, err) && !err.empty());
        s.tx.grid = "KO26ab"; s.link.port = 0;
        CHECK(!s.request(r, err) && err.find("port") != std::string::npos);
    }
    {   // the sweep-ID mode: default 0 (classic), kept in the file, clamped to 0 .. 2, passed on as the generator option
        Settings s;
        CHECK(s.tx.sweepMode == 0);
        s.tx.sweepMode = 2;
        CHECK(Settings::parse(s.text()).tx.sweepMode == 2);
        s.tx.sweepMode = 9; s.sanitize();
        CHECK(s.tx.sweepMode == 2);
        s.tx.sweepMode = 1; s.tx.callsign = "LY2ABC"; s.tx.grid = "KO26ab";
        dect2::TxRequest r; std::string err;
        CHECK(s.request(r, err) && r.opt["kaal.sweepMode"] == 1);
    }
    {   // the settings folder can be moved away from the real one
#ifdef _WIN32
        _putenv_s("ONAIR_KAAL_CONFIG_DIR", "/tmp/onair-kaal-test");
#else
#ifdef _WIN32
        _putenv_s("ONAIR_KAAL_CONFIG_DIR", "/tmp/onair-kaal-test");
#else
        setenv("ONAIR_KAAL_CONFIG_DIR", "/tmp/onair-kaal-test", 1);
#endif
#endif
        CHECK(configDir() == "/tmp/onair-kaal-test");
    }
    {   // KA Link: on by default, and the choice is kept
        Settings d;
        CHECK(d.kaLink);
        d.kaLink = false;
        CHECK(!Settings::parse(d.text()).kaLink);
        CHECK(Settings::parse("").kaLink);
    }
    if (!fails) puts("test_kaalapp_settings: ok");
    return fails ? 1 : 0;
}
