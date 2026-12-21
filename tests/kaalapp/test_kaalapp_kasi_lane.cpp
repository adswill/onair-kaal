// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// KASI through the app: a picture file goes through KaalmTxController (kind KASI, once) to a WAV; AutoReceiver in the KASI mode gives the picture
// back with its callsign (PSNR above 20 dB). The sender refuses to start without a picture; settings round trip; audio-band kinds.
#include "auto_rx.h"
#include "kasi_lane.h"
#include "kaalm_tx.h"
#include "kaalm_tx_settings.h"
#include "api_settings.h"
#include "kaan/kasi.h"
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>
using namespace kaalapp;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)
int main() {
    kasi::Image img; img.w = 160; img.h = 128; img.rgb.resize(160 * 128 * 3);
    for (int y = 0; y < 128; y++) for (int x = 0; x < 160; x++) { uint8_t* p = &img.rgb[(y * 160 + x) * 3]; p[0] = (uint8_t)(x * 255 / 159); p[1] = (uint8_t)(y * 255 / 127); p[2] = (uint8_t)(((x / 16 + y / 16) & 1) ? 220 : 40); }
    const kasi::Mode& m = kasi::kModes[0];
    const kasi::Image ref = kasi::fitImage(img, m.pixels);
    KaalmTxController tx; KaalmTxConfig c; c.kind = TxKind::Kasi; c.toWav = true; c.wavPath = "/tmp/kasi_none.wav"; c.seconds = 5;
    std::string err;
    CHECK(!tx.start(c, err) && !err.empty(), "started without a picture");
    KaalmTxSettings s; s.kind = 13; s.kasiPicture = "a.png"; s.kasiSize = 2; s.kasiRepeat = false; s.kasiQuality = 2; s.kasiReach = 1;
    const KaalmTxSettings r = KaalmTxSettings::parse(s.text());
    CHECK(r.kind == 13 && r.kasiPicture == "a.png" && r.kasiSize == 2 && !r.kasiRepeat && r.kasiQuality == 2 && r.kasiReach == 1, "settings round trip");
    s.kasiQuality = 9; s.kasiReach = -4;
    { const KaalmTxSettings c2 = KaalmTxSettings::parse(s.text()); CHECK(c2.kasiQuality == 2 && c2.kasiReach == 0, "variant clamped: %d %d", c2.kasiQuality, c2.kasiReach); }
    CHECK(KaalmTxSettings().kasiQuality == 0 && KaalmTxSettings().kasiReach == 0, "defaults are Normal");
    CHECK(kasiVariantText(1, 1) == "High quality, Far reach" && kasiVariantText(2, 2) == "Best quality, Very far reach", "variant text");
    CHECK(std::string(apiChoiceName(kApiKasiQualities, 1)) == "high" && apiChoice(kApiKasiReaches, "veryfar") == 2, "api names");
    // the app path: a picture file, KaalmTxController (kind KASI, once) to a WAV, AutoReceiver in the KASI mode gets it back
    CHECK(txKindIsAudioBand((int)TxKind::KaalLite) && txKindIsAudioBand((int)TxKind::Kacw) && txKindIsAudioBand((int)TxKind::Kasi) && txKindIsAudioBand((int)TxKind::KaalHf) && !txKindIsAudioBand((int)TxKind::KaalM), "audio-band kinds");
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("kasi_app_" + std::to_string((long)std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(dir);
    KasiPicture src; src.w = img.w; src.h = img.h; src.rgb = img.rgb;
    CHECK(saveKasiPicture(src, (dir / "p.png").string()), "picture file");
    // every variant of 2k: sender (KaalmTxController, once) -> WAV -> AutoReceiver in the KASI mode; the receiver reports the variant it found
    for (int q = 0; q < 3; q++) for (int rc = 0; rc < 3; rc++) {
        if (q && rc) continue;   // the two ends of one axis at a time
        KaalmTxController ctl; KaalmTxConfig k; k.kind = TxKind::Kasi; k.kasiFile = (dir / "p.png").string(); k.kasiSize = 0; k.kasiRepeat = false; k.kasiQuality = q; k.kasiReach = rc;
        k.toWav = true; k.wavPath = (dir / ("o" + std::to_string(q) + std::to_string(rc) + ".wav")).string(); k.seconds = 120; k.slot[0].callsign = "LY1KA";
        CHECK(ctl.start(k, err), "start q%d r%d: %s", q, rc, err.c_str());
        for (int i = 0; i < 12000 && ctl.running(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        ctl.stop();
        std::ifstream f(k.wavPath, std::ios::binary);
        const std::vector<char> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        f.close();
        std::vector<dect2::cf32> wav;
        for (size_t at = 44; at + 4 <= b.size(); at += 4) { int16_t s2[2]; std::memcpy(s2, &b[at], 4); wav.emplace_back(s2[0] / 32768.f, s2[1] / 32768.f); }
        const double want = kasi::variantSeconds(m, q, rc);
        std::printf("quality %d reach %d: wav %.1f s (air about %.1f s)\n", q, rc, wav.size() / 48000.0, want);
        CHECK(wav.size() > (size_t)((want - 2) * 48000) && wav.size() < (size_t)((want + 8) * 48000), "q%d r%d sent once: %.1f s, wanted about %.1f", q, rc, wav.size() / 48000.0, want);
        AutoReceiver rx; rx.setSilent(true); rx.setMode(13); rx.setAsync(true); rx.configure(48000);
        for (size_t at = 0; at < wav.size(); at += 4096) rx.feed(&wav[at], std::min<size_t>(4096, wav.size() - at));
        rx.flush();
        const std::vector<dect2::cf32> tail(24000);   // the view is rebuilt at most every 0.2 s of signal: half a second of quiet after the send refreshes it, as in the running app
        rx.feed(tail.data(), tail.size());
        const AutoView av = rx.view();
        CHECK(!av.kasi.pictures.empty(), "q%d r%d: no picture through AutoReceiver (stage %d)", q, rc, av.kasi.stage);
        if (av.kasi.pictures.empty()) continue;
        const KasiPicture& p = av.kasi.pictures[0];
        CHECK(p.callsign == "LY1KA", "app callsign '%s'", p.callsign.c_str());
        CHECK(p.quality == q && p.reach == rc, "q%d r%d: receiver found quality %d reach %d", q, rc, p.quality, p.reach);
        double e = 0; if (p.rgb.size() == ref.rgb.size()) for (size_t i = 0; i < p.rgb.size(); i++) { const double d = (double)p.rgb[i] - ref.rgb[i]; e += d * d; }
        const double psnr = e > 0 ? 10 * std::log10(255.0 * 255.0 / (e / (double)ref.rgb.size())) : 99;
        CHECK(p.rgb.size() == ref.rgb.size() && psnr > 20, "q%d r%d app psnr %.1f", q, rc, psnr);
    }
    std::error_code ec; std::filesystem::remove_all(dir, ec);
    if (fails) { std::printf("%d FAILED\n", fails); return 1; }
    std::printf("kasi_lane ok\n");
    return 0;
}
