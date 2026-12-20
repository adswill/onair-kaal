// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// KAVL through the Broadcast controller: a test clip -> KaalmTxController (kind KAVL) -> a WAV file -> KavlRx -> pictures. Skips (and passes)
// when ffmpeg or its AV1 / Opus encoders are not there. Also: the kind's numbers (14) and settings round trip.
#include "kaalm_tx.h"
#include "kaalm_tx_settings.h"
#include "kavl_rx.h"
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
    CHECK((int)TxKind::Kavl == 14, "KAVL is kind 14");
    {
        KaalmTxSettings s;
        s.kind = 14; s.kavlProfile = 9; s.kavlFile = "/x/clip.mp4"; s.kavlLoop = false;
        const KaalmTxSettings t = KaalmTxSettings::parse(s.text());
        CHECK(t.kind == 14 && t.kavlProfile == 9 && t.kavlFile == "/x/clip.mp4" && !t.kavlLoop, "KAVL settings round trip");
    }
    if (!haveEncoders()) { std::printf("SKIP: no ffmpeg with libsvtav1 and libopus\n"); return fails ? 1 : 0; }
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("kaal_kavl_tx_" + std::to_string((long)std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(dir);
    const std::string clip = (dir / "clip.mkv").string(), wav = (dir / "out.wav").string();
    const std::string mk = shellQuote(findTool("ffmpeg")) + " -hide_banner -loglevel error -y -f lavfi -i testsrc=duration=4:size=320x240:rate=15 -f lavfi -i sine=frequency=440:duration=4 -c:v ffv1 -c:a pcm_s16le " + shellQuote(clip);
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
    c.seconds = 30;   // the clip ends the run first
    KaalmTxController tx;
    std::string err;
    CHECK(tx.start(c, err), "start: %s", err.c_str());
    for (int i = 0; i < 6000 && tx.running(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(!tx.running(), "a video that is not looped ends the run by itself");
    tx.stop();
    CHECK(std::fabs(tx.occupiedHz() - 135000.0) < 1000.0, "occupied width %.0f Hz", tx.occupiedHz());
    std::ifstream fi(wav, std::ios::binary);
    std::vector<char> bytes((std::istreambuf_iterator<char>(fi)), std::istreambuf_iterator<char>());
    fi.close();
    uint32_t rate = 0, data = 0;
    if (bytes.size() >= 44) { std::memcpy(&rate, &bytes[24], 4); std::memcpy(&data, &bytes[40], 4); }
    std::printf("WAV: %u Hz, %.2f s %s\n", rate, rate ? data / 4.0 / rate : 0.0, tx.lastError().c_str());
    CHECK(rate > 100000 && data / 4.0 / (rate ? rate : 1) > 2.5, "WAV holds the signal");
    int pics = 0;
    long lost = -1;
    if (!fails) {
        KavlRx rx(rate, 0);
        CHECK(rx.start(), "receiver start");
        std::vector<kavl::cf> x(8192);
        KavlRx::Picture pic;
        const size_t total = data / 4;
        for (size_t o = 0; o < total; o += x.size()) {
            const size_t n = std::min(x.size(), total - o);
            for (size_t i = 0; i < n; i++) { int16_t s[2]; std::memcpy(s, &bytes[44 + 4 * (o + i)], 4); x[i] = kavl::cf(s[0] / 32768.f, s[1] / 32768.f); }
            rx.push(x.data(), n);
            if (rx.latestPicture(pic)) pics++;
        }
        for (int i = 0; i < 400 && pics < 3; i++) { std::this_thread::sleep_for(std::chrono::milliseconds(25)); if (rx.latestPicture(pic)) pics++; }
        lost = rx.lost();
        rx.stop();
    }
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::printf("pictures %d, lost %ld\n", pics, lost);
    CHECK(pics >= 3, "pictures decoded from the WAV (%d)", pics);
    if (fails) { std::printf("%d FAILED\n", fails); return 1; }
    std::printf("OK\n");
    return 0;
}
