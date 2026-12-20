// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// KAVL in the Listen page's receiver: a test clip -> KaalmTxController (kind KAVL) -> a WAV file -> AutoReceiver in mode KAVL -> pictures in the view.
// Skips (and passes) when ffmpeg or its AV1 / Opus encoders are not there.
#include "kaalm_tx.h"
#include "kaalm_tx_settings.h"
#include "auto_rx.h"
#include "process.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <thread>

using namespace kaalapp;

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL: "); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)

static bool haveEncoders() {
    const std::string ff = findTool("ffmpeg");
    if (ff.empty()) return false;
    FILE* p = processOpen(shellQuote(ff) + " -hide_banner -encoders 2>&1");
    if (!p) return false;
    std::string all;
    char b[512];
    while (std::fgets(b, sizeof(b), p)) all += b;
    processClose(p);
    return all.find("libsvtav1") != std::string::npos && all.find("libopus") != std::string::npos;
}

int main() {
    if (!haveEncoders()) { std::printf("SKIP: no ffmpeg with libsvtav1 and libopus\n"); return 0; }
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("kaal_kavl_rx_" + std::to_string((long)std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(dir);
    const std::string clip = (dir / "clip.mkv").string(), wav = (dir / "out.wav").string();
    const std::string mk = shellQuote(findTool("ffmpeg")) + " -hide_banner -loglevel error -y -f lavfi -i testsrc=duration=30:size=320x240:rate=15 -f lavfi -i sine=frequency=440:duration=30 -c:v ffv1 -c:a pcm_s16le " + shellQuote(clip);
    if (processRun(mk) != 0) { std::printf("FAIL: could not make the test clip\n"); return 1; }
    KaalmTxConfig c;
    c.kind = TxKind::Kavl;
    c.kavlProfile = 0;
    c.kavlFile = clip;
    c.kavlLoop = false;
    c.slot[0].name = "Test";
    c.slot[0].callsign = "TEST";
    c.toWav = true;
    c.wavPath = wav;
    c.seconds = 30;
    KaalmTxController tx;
    std::string err;
    CHECK(tx.start(c, err), "start: %s", err.c_str());
    for (int i = 0; i < 6000 && tx.running(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    tx.stop();
    std::ifstream fi(wav, std::ios::binary);
    std::vector<char> bytes((std::istreambuf_iterator<char>(fi)), std::istreambuf_iterator<char>());
    fi.close();
    uint32_t rate = 0, data = 0;
    if (bytes.size() >= 44) { std::memcpy(&rate, &bytes[24], 4); std::memcpy(&data, &bytes[40], 4); }
    CHECK(rate > 100000 && data > 0, "WAV holds the signal");
    int rev = 0, w = 0, h = 0;
    std::string name;
    long lost = -1;
    if (!fails) {
        for (int pass = 0; pass < 2; pass++) {   // pass 0: automatic mode must not show KAVL pictures; pass 1: the KAVL mode
            AutoReceiver rx;
            rx.configure(rate);
            rx.setSilent(true);
            rx.setMode(pass == 0 ? 0 : 14);
            std::vector<dect2::cf32> x(8192);
            const size_t total = data / 4;
            for (size_t o = 0; o < total; o += x.size()) {
                const size_t n = std::min(x.size(), total - o);
                for (size_t i = 0; i < n; i++) { int16_t s[2]; std::memcpy(s, &bytes[44 + 4 * (o + i)], 4); x[i] = dect2::cf32(s[0] / 32768.f, s[1] / 32768.f); }
                rx.feed(x.data(), n);
                rx.flush();   // a real radio is slow; this test is not
            }
            std::fill(x.begin(), x.end(), dect2::cf32(0, 0));
            for (int i = 0; i < 400 && !(pass == 1 && rev >= 3); i++) {   // the decoder works on its own thread: keep the view fresh
                rx.flush();
                rx.feed(x.data(), 1024);
                const auto v = rx.viewShared();
                if (v) { rev = v->kavl.pictureRev; w = v->kavl.w; h = v->kavl.h; name = v->stationName; lost = v->kavl.lost; }
                if (pass == 0 && i == 40) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
            }
            if (pass == 0) { CHECK(rev == 0, "no KAVL pictures in automatic mode (%d)", rev); rev = 0; }
        }
    }
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::printf("pictures %d (%dx%d), station '%s', lost %ld\n", rev, w, h, name.c_str(), lost);
    CHECK(rev >= 3 && w >= 320 && h >= 240, "pictures decoded in the receiver (%d, %dx%d)", rev, w, h);
    if (fails) { std::printf("%d FAILED\n", fails); return 1; }
    std::printf("OK\n");
    return 0;
}
