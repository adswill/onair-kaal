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
#include <random>
#include <thread>
using namespace kaalapp;
static int fails = 0;
static const double kWeakSnrDb = 0;   // the picture band's own signal to noise
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)
static std::vector<dect2::cf32> readWav(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    const std::vector<char> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    std::vector<dect2::cf32> w;
    for (size_t at = 44; at + 4 <= b.size(); at += 4) { int16_t s2[2]; std::memcpy(s2, &b[at], 4); w.emplace_back(s2[0] / 32768.f, s2[1] / 32768.f); }
    return w;
}
static double psnrOf(const kasi::Image& ref, const KasiPicture& p) {
    if (p.rgb.size() != ref.rgb.size()) return 0;
    double e = 0; for (size_t i = 0; i < p.rgb.size(); i++) { const double d = (double)p.rgb[i] - ref.rgb[i]; e += d * d; }
    return e > 0 ? 10 * std::log10(255.0 * 255.0 / (e / (double)ref.rgb.size())) : 99;
}
static AutoView hear(const std::vector<dect2::cf32>& wav, double rate) {
    AutoReceiver rx; rx.setSilent(true); rx.setMode(13); rx.setAsync(true); rx.configure(rate);
    for (size_t at = 0; at < wav.size(); at += 4096) rx.feed(&wav[at], std::min<size_t>(4096, wav.size() - at));
    rx.flush();
    const std::vector<dect2::cf32> tail((size_t)(rate / 2));   // the view is rebuilt at most every 0.2 s of signal: quiet after the send refreshes it, as in the running app
    rx.feed(tail.data(), tail.size());
    return rx.view();
}
static void sendOnce(const std::string& pic, int size, const std::string& wavPath, std::vector<dect2::cf32>& wav) {
    KaalmTxController ctl; KaalmTxConfig k; k.kind = TxKind::Kasi; k.kasiFile = pic; k.kasiSize = size; k.kasiRepeat = false;
    k.toWav = true; k.wavPath = wavPath; k.seconds = 120; k.slot[0].callsign = "LY1KA";
    std::string err;
    CHECK(ctl.start(k, err), "start size %d: %s", size, err.c_str());
    for (int i = 0; i < 12000 && ctl.running(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    ctl.stop();
    wav = readWav(wavPath);
}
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
    // the wide sizes: 16k (48 kHz audio) and 32k (96 kHz audio) through the sender, a WAV at the size's own rate and AutoReceiver at that rate
    for (int size = 3; size <= 4; size++) {
        std::vector<dect2::cf32> wav;
        sendOnce((dir / "p.png").string(), size, (dir / ("w" + std::to_string(size) + ".wav")).string(), wav);
        const kasi::Mode& wm = kasi::kModes[size];
        const double rate = kasi::sampleRate(wm);
        std::printf("size %s: wav %.1f s at %.0f Hz\n", wm.name, wav.size() / rate, rate);
        CHECK(wav.size() > (size_t)(wm.seconds * rate), "%s sent once: too short (%.1f s)", wm.name, wav.size() / rate);
        const AutoView av = hear(wav, rate);
        CHECK(!av.kasi.pictures.empty(), "%s: no picture (stage %d)", wm.name, av.kasi.stage);
        if (av.kasi.pictures.empty()) continue;
        const KasiPicture& p = av.kasi.pictures[0];
        const kasi::Image wref = kasi::fitImage(img, wm.pixels);
        CHECK(p.mode == wm.name && p.callsign == "LY1KA", "%s: mode '%s' callsign '%s'", wm.name, p.mode.c_str(), p.callsign.c_str());
        CHECK(psnrOf(wref, p) > 20, "%s psnr %.1f", wm.name, psnrOf(wref, p));
        CHECK(p.takes == 1 && p.heard > 0.99, "%s takes %d heard %.2f", wm.name, p.takes, p.heard);
    }
    // repeats: three sends in noise, one buffer per send; combined they are sharper than one, and a cut send shows a picture while it arrives
    {
        std::vector<dect2::cf32> one;
        sendOnce((dir / "p.png").string(), 0, (dir / "r.wav").string(), one);
        size_t last = one.size(); while (last > 0 && std::abs(one[last - 1]) < 1e-4f) last--;
        one.resize(last);
        double pw = 0; for (const auto& x : one) pw += std::norm(x); pw /= (double)one.size();
        const double snrDb = kWeakSnrDb;
        const double sigma = std::sqrt(pw / std::pow(10.0, snrDb / 10) * (48000.0 / 2500.0) / 2);   // per component; the picture's band is about 2.5 kHz of 48 kHz
        std::mt19937 rng(7); std::normal_distribution<double> nd(0, 1);
        auto noisy = [&](const std::vector<dect2::cf32>& s) { std::vector<dect2::cf32> o = s; for (auto& x : o) x += dect2::cf32((float)(sigma * nd(rng)), (float)(sigma * nd(rng))); return o; };
        auto gap = [&](double sec) { std::vector<dect2::cf32> g((size_t)(sec * 48000)); return noisy(g); };
        std::vector<dect2::cf32> three = gap(2), single = gap(2);
        for (int i = 0; i < 3; i++) { const std::vector<dect2::cf32> t1 = noisy(one), g1 = gap(4); if (i == 0) { single.insert(single.end(), t1.begin(), t1.end()); const auto g2 = gap(4); single.insert(single.end(), g2.begin(), g2.end()); } three.insert(three.end(), t1.begin(), t1.end()); three.insert(three.end(), g1.begin(), g1.end()); }
        const AutoView a1 = hear(single, 48000), a3 = hear(three, 48000);
        CHECK(!a1.kasi.pictures.empty() && !a3.kasi.pictures.empty(), "repeats: no picture (one %zu, three %zu)", a1.kasi.pictures.size(), a3.kasi.pictures.size());
        if (!a1.kasi.pictures.empty() && !a3.kasi.pictures.empty()) {
            const double p1 = psnrOf(ref, a1.kasi.pictures[0]), p3 = psnrOf(ref, a3.kasi.pictures[0]);
            std::printf("repeats at %.1f dB: one send psnr %.2f (takes %d), three sends psnr %.2f (takes %d, pictures %zu)\n", snrDb, p1, a1.kasi.pictures[0].takes, p3, a3.kasi.pictures[0].takes, a3.kasi.pictures.size());
            CHECK(a1.kasi.pictures[0].takes == 1 && a3.kasi.pictures[0].takes == 3, "takes one %d three %d", a1.kasi.pictures[0].takes, a3.kasi.pictures[0].takes);
            CHECK(a3.kasi.pictures.size() == 1, "three repeats of one picture are one picture, got %zu", a3.kasi.pictures.size());
            CHECK(p3 > p1 + 0.5, "three sends (%.2f dB) not better than one (%.2f dB)", p3, p1);
        }
        // a send cut at 60 %: the picture so far is shown while it arrives, with how much was heard
        std::vector<dect2::cf32> cut(one.begin(), one.begin() + (long)(one.size() * 6 / 10));
        AutoReceiver rx; rx.setSilent(true); rx.setMode(13); rx.setAsync(true); rx.configure(48000);
        for (size_t at = 0; at < cut.size(); at += 4096) rx.feed(&cut[at], std::min<size_t>(4096, cut.size() - at));
        rx.flush();
        const std::vector<dect2::cf32> q(24000); rx.feed(q.data(), q.size());
        const AutoView ac = rx.view();
        CHECK(ac.kasi.arriving && !ac.kasi.live.rgb.empty(), "cut send: no preview (arriving %d)", (int)ac.kasi.arriving);
        CHECK(ac.kasi.live.heard > 0.3 && ac.kasi.live.heard < 0.85, "cut send heard %.2f", ac.kasi.live.heard);
        std::printf("cut send: heard %.2f, preview psnr %.1f\n", ac.kasi.live.heard, psnrOf(ref, ac.kasi.live));
    }
    std::error_code ec; std::filesystem::remove_all(dir, ec);
    if (fails) { std::printf("%d FAILED\n", fails); return 1; }
    std::printf("kasi_lane ok\n");
    return 0;
}
