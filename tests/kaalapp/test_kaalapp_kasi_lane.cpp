// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KASI through the app: a picture is encoded (closed library), made upper-sideband IQ, fed to KasiLane in odd pieces; the lane gives the
// picture back with its callsign (PSNR above 20 dB). The sender refuses to start without a picture; settings round trip.
#include "kasi_lane.h"
#include "kaalm_tx.h"
#include "kaalm_tx_settings.h"
#include "kaan/kasi.h"
#include <cmath>
#include <cstdio>
using namespace kaalapp;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)
int main() {
    kasi::Image img; img.w = 160; img.h = 128; img.rgb.resize(160 * 128 * 3);
    for (int y = 0; y < 128; y++) for (int x = 0; x < 160; x++) { uint8_t* p = &img.rgb[(y * 160 + x) * 3]; p[0] = (uint8_t)(x * 255 / 159); p[1] = (uint8_t)(y * 255 / 127); p[2] = (uint8_t)(((x / 16 + y / 16) & 1) ? 220 : 40); }
    const kasi::Mode& m = kasi::kModes[0];
    const kasi::Image ref = kasi::fitImage(img, m.pixels);
    const std::vector<float> a = kasi::encode(ref, m, "LY1KA");
    const std::vector<kasi::cd> an = kasi::analytic(a);
    std::vector<dect2::cf32> iq(an.size() + 96000);
    for (size_t i = 0; i < an.size(); i++) iq[i] = dect2::cf32((float)an[i].real(), (float)an[i].imag());
    KasiLane lane; lane.configure(48000); lane.setAsync(true);
    for (size_t at = 0; at < iq.size();) { const size_t n = std::min<size_t>(1777, iq.size() - at); lane.feed(iq.data() + at, n); at += n; }
    lane.flush();
    const KasiView v = lane.view();
    CHECK(!v.pictures.empty(), "no picture came back (stage %d)", v.stage);
    if (!v.pictures.empty()) {
        const KasiPicture& p = v.pictures[0];
        CHECK(p.callsign == "LY1KA", "callsign '%s'", p.callsign.c_str());
        CHECK(p.w == ref.w && p.h == ref.h && p.rgb.size() == ref.rgb.size(), "size %d x %d", p.w, p.h);
        double e = 0; if (p.rgb.size() == ref.rgb.size()) for (size_t i = 0; i < p.rgb.size(); i++) { const double d = (double)p.rgb[i] - ref.rgb[i]; e += d * d; }
        const double psnr = e > 0 ? 10 * std::log10(255.0 * 255.0 / (e / (double)ref.rgb.size())) : 99;
        std::printf("psnr %.1f dB, snr %.1f\n", psnr, p.snrDb);
        CHECK(psnr > 20, "psnr %.1f", psnr);
    }
    KaalmTxController tx; KaalmTxConfig c; c.kind = TxKind::Kasi; c.toWav = true; c.wavPath = "/tmp/kasi_none.wav"; c.seconds = 5;
    std::string err;
    CHECK(!tx.start(c, err) && !err.empty(), "started without a picture");
    KaalmTxSettings s; s.kind = 13; s.kasiPicture = "a.png"; s.kasiSize = 2; s.kasiRepeat = false;
    const KaalmTxSettings r = KaalmTxSettings::parse(s.text());
    CHECK(r.kind == 13 && r.kasiPicture == "a.png" && r.kasiSize == 2 && !r.kasiRepeat, "settings round trip");
    if (fails) { std::printf("%d FAILED\n", fails); return 1; }
    std::printf("kasi_lane ok\n");
    return 0;
}
