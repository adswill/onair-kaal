// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// KAVL through the app's classes: an ffmpeg test clip -> KavlTx -> IQ -> KavlRx -> pictures decoded, nothing lost. Skips (and passes) when ffmpeg or
// its AV1 / Opus encoders are not there.
#include "kavl_rx.h"
#include "kavl_tx.h"
#include "process.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <thread>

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
    if (!haveEncoders()) {
        std::printf("SKIP: no ffmpeg with libsvtav1 and libopus\n");
        return 0;
    }
    const std::string clip = (std::filesystem::temp_directory_path() / "kaal_kavl_loop.mkv").string();
    const std::string mk = shellQuote(findTool("ffmpeg")) + " -hide_banner -loglevel error -y -f lavfi -i testsrc=duration=4:size=320x240:rate=15 -f lavfi -i sine=frequency=440:duration=4 -c:v ffv1 -c:a pcm_s16le " + shellQuote(clip);
    if (processRun(mk) != 0) { std::printf("FAIL: could not make the test clip\n"); return 1; }
    KavlTx::Settings s;
    s.profile = 0;
    s.file = clip;
    s.callsign = "TEST";
    s.station = "Test";
    s.loop = false;
    KavlTx tx(s);
    tx.prepare();
    while (tx.preparing()) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (!tx.ready()) { std::printf("FAIL: encode: %s\n", tx.message().c_str()); return 1; }
    KavlRx rx(tx.sampleRate(), s.profile);
    if (!tx.start() || !rx.start()) { std::printf("FAIL: start: %s %s\n", tx.message().c_str(), rx.error().c_str()); return 1; }
    std::vector<kavl::cf> buf(65536);
    int pics = 0, idle = 0;
    KavlRx::Picture pic;
    while (!tx.finished() && idle < 3000) {
        const size_t n = tx.read(buf.data(), buf.size());
        if (n) { rx.push(buf.data(), n); idle = 0; } else { std::this_thread::sleep_for(std::chrono::milliseconds(5)); idle++; }
        if (rx.latestPicture(pic)) pics++;
    }
    for (int i = 0; i < 400 && pics < 3; i++) { std::this_thread::sleep_for(std::chrono::milliseconds(25)); if (rx.latestPicture(pic)) pics++; }
    const long lost = rx.lost();
    const auto st = rx.stats();
    tx.stop();
    rx.stop();
    std::filesystem::remove(clip);
    std::printf("pictures %d (%dx%d), frames %ld, lost %ld\n", pics, pic.w, pic.h, st.frames, lost);
    if (pics < 3 || pic.w <= 0 || lost != 0) { std::printf("FAIL\n"); return 1; }
    std::printf("OK\n");
    return 0;
}
