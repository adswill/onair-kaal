// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// A web stream as input: a small web server on this computer sends a WAV file with a tone, the source must deliver that tone.
#include "web_source.h"
#include "net/netcompat.h"
#include <chrono>
#include <cmath>
#include <cstdio>
#include <thread>

static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); g_fail++; } } while (0)

int main() {
    dect2::netInit();
    CHECK(kaalapp::webAddress("  radio.example:8000/live ") == "http://radio.example:8000/live", "address");
    CHECK(kaalapp::webAddress("https://x/y") == "https://x/y" && kaalapp::webAddress("  ").empty(), "address");
    std::vector<uint8_t> wav;
    const uint32_t frames = 48000 * 4, bytes = frames * 4;
    auto put = [&](const char* s) { wav.insert(wav.end(), s, s + 4); };
    auto u32 = [&](uint32_t v) { for (int i = 0; i < 4; i++) wav.push_back((uint8_t)(v >> (8 * i))); };
    auto u16 = [&](uint16_t v) { wav.push_back((uint8_t)v); wav.push_back((uint8_t)(v >> 8)); };
    put("RIFF"); u32(36 + bytes); put("WAVE"); put("fmt "); u32(16); u16(1); u16(2); u32(48000); u32(48000 * 4); u16(4); u16(16); put("data"); u32(bytes);
    for (uint32_t i = 0; i < frames; i++) { const int16_t v = (int16_t)(10000 * std::sin(2 * 3.14159265358979 * 440 * i / 48000.0)); u16((uint16_t)v); u16((uint16_t)v); }

    const dect2::sock_t s = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t n = sizeof a;
    CHECK(dect2::netgate::bind(s, (const sockaddr*)&a, sizeof a) == 0 && listen(s, 4) == 0 && getsockname(s, (sockaddr*)&a, &n) == 0, "server");
    std::atomic<bool> quit{false};
    std::thread server([&] {
        while (!quit) {
            if (dect2::sockWait(s, false, 20) <= 0) continue;
            const dect2::sock_t c = accept(s, nullptr, nullptr);
            char req[2048];
            dect2::sockRecv(c, req, sizeof req);
            const std::string head = "HTTP/1.0 200 OK\r\nContent-Type: audio/wav\r\nContent-Length: " + std::to_string(wav.size()) + "\r\nConnection: close\r\n\r\n";
            dect2::sockSend(c, head.data(), head.size());
            for (size_t at = 0; at < wav.size() && !quit;) {
                if (dect2::sockWait(c, true, 20) <= 0) continue;
                const long long k = dect2::sockSend(c, wav.data() + at, std::min<size_t>(4096, wav.size() - at));
                if (k <= 0) break;
                at += (size_t)k;
            }
            dect2::sockClose(c);
        }
    });
    {
        kaalapp::WebStreamSource src;
        src.beginLive();
        src.start("127.0.0.1:" + std::to_string(ntohs(a.sin_port)) + "/tone.wav");
        std::vector<float> got, block(960);
        for (int i = 0; i < 400 && got.size() < 2 * 48000; i++) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            if (src.readySeconds() < 0.2) continue;
            src.read(block.data(), 480);
            got.insert(got.end(), block.begin(), block.end());
        }
        double sq = 0;
        int crossings = 0;
        for (size_t i = got.size() / 2; i + 2 < got.size(); i += 2) { sq += got[i] * got[i]; crossings += got[i] <= 0 && got[i + 2] > 0; }
        const double secs = got.size() / 4 / 48000.0, rms = std::sqrt(sq / (got.size() / 4.0));
        printf("status %s, %.2f s of audio, level %.3f, %.0f Hz\n", src.status().c_str(), got.size() / 96000.0, rms, crossings / secs);
        CHECK(got.size() >= 48000 && rms > 0.15 && std::fabs(crossings / secs - 440) < 15, "not the tone");
        const auto t0 = std::chrono::steady_clock::now();
        src.stop();
        CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(2), "stop is slow");
    }
    {   // an address nobody answers: stop() must not wait for it
        kaalapp::WebStreamSource src;
        src.start("http://10.255.255.1/x");
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        const auto t0 = std::chrono::steady_clock::now();
        src.stop();
        CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(2), "stop waits for a dead address");
    }
    quit = true;
    server.join();
    dect2::sockClose(s);
    if (g_fail) { printf("kaalapp_web: %d FAILED\n", g_fail); return 1; }
    printf("kaalapp_web: all passed\n");
}
