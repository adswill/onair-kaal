// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// Developer tool: a KAVL transmission as a 16-bit I/Q WAV (for kaalm_fake_rtl PORT wav FILE.wav, to photograph the receiver headless):
//   kavl_make_wav OUT.wav [SECONDS=8] [PROFILE=7]      (needs ffmpeg; the picture is a test card with a tone)
#include "kavl_tx.h"
#include "process.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <thread>
#include <vector>

int main(int argc, char** argv) {
    if (argc < 2 || findTool("ffmpeg").empty()) { std::printf("usage: kavl_make_wav OUT.wav [SECONDS=8] [PROFILE=7]  (needs ffmpeg)\n"); return 2; }
    const int sec = argc > 2 ? std::atoi(argv[2]) : 8, profile = argc > 3 ? std::atoi(argv[3]) : 7;
    const std::string clip = (std::filesystem::temp_directory_path() / "kavl_make_wav.mkv").string();
    const std::string mk = shellQuote(findTool("ffmpeg")) + " -hide_banner -loglevel error -y -f lavfi -i testsrc2=duration=" + std::to_string(sec) + ":size=640x360:rate=30 -f lavfi -i sine=frequency=440:duration=" +
                           std::to_string(sec) + ":sample_rate=48000 -ac 2 -c:v ffv1 -c:a pcm_f32le " + shellQuote(clip);
    if (processRun(mk) != 0) { std::printf("could not make the clip\n"); return 1; }
    KavlTx::Settings s;
    s.profile = profile;
    s.file = clip;
    s.callsign = "TEST";
    s.station = "Test";
    s.loop = false;
    KavlTx tx(s);
    tx.prepare();
    while (tx.preparing()) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (!tx.ready() || !tx.start()) { std::printf("transmitter: %s\n", tx.message().c_str()); return 1; }
    std::vector<float> iq;   // as made; scaled to the WAV's range at the end (the modulator's peaks go past 1)
    std::vector<kavl::cf> buf(65536);
    int idle = 0;
    while (!tx.finished() && idle < 3000) {
        const size_t n = tx.read(buf.data(), buf.size());
        if (!n) { std::this_thread::sleep_for(std::chrono::milliseconds(5)); idle++; continue; }
        idle = 0;
        for (size_t i = 0; i < n; i++) {
            iq.push_back(buf[i].real());
            iq.push_back(buf[i].imag());
        }
    }
    const double rate = tx.sampleRate();
    tx.stop();
    std::filesystem::remove(clip);
    float peak = 1e-6f;
    for (const float x : iq) peak = std::max(peak, std::fabs(x));
    std::vector<int16_t> pcm(iq.size());
    for (size_t i = 0; i < iq.size(); i++) pcm[i] = static_cast<int16_t>(std::lrint(iq[i] / peak * 0.9f * 32767.f));
    FILE* f = std::fopen(argv[1], "wb");
    if (!f) return 1;
    const uint32_t data = static_cast<uint32_t>(pcm.size() * 2), r = static_cast<uint32_t>(rate), byteRate = r * 4, riff = 36 + data, fmtLen = 16;
    const uint16_t pcmTag = 1, ch = 2, align = 4, bits = 16;
    std::fwrite("RIFF", 1, 4, f); std::fwrite(&riff, 4, 1, f); std::fwrite("WAVEfmt ", 1, 8, f); std::fwrite(&fmtLen, 4, 1, f);
    std::fwrite(&pcmTag, 2, 1, f); std::fwrite(&ch, 2, 1, f); std::fwrite(&r, 4, 1, f); std::fwrite(&byteRate, 4, 1, f); std::fwrite(&align, 2, 1, f); std::fwrite(&bits, 2, 1, f);
    std::fwrite("data", 1, 4, f); std::fwrite(&data, 4, 1, f); std::fwrite(pcm.data(), 2, pcm.size(), f);
    std::fclose(f);
    std::printf("%s: %zu samples at %.0f Hz (%.1f s), profile %d\n", argv[1], pcm.size() / 2, rate, pcm.size() / 2 / rate, profile);
    return idle >= 3000 ? 1 : 0;
}
