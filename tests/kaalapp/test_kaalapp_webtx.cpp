// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// A web stream on air: a small web server on this computer sends a tone in real time (like an Icecast station), the transmitter takes it in
// real time. No silence may be inserted and the output may have no gaps. (The web input once stopped downloading at 0.8 s ahead while the
// transmitter waited for a whole 4.8 s segment: every segment timed out and went out almost silent.)
#include "kaalm_tx.h"
#include "web_source.h"
#include "net/netcompat.h"
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

using namespace kaalapp;
using Clock = std::chrono::steady_clock;

class PacedSink : public dect2::TxSink {
public:
    bool open(const dect2::TxTune& t, std::string&) override { rate = t.sampleRate; next = Clock::now(); return true; }
    bool write(const dect2::cf32*, size_t n, std::string&) override {
        next += std::chrono::nanoseconds((long long)(1e9 * (double)n / rate));
        std::this_thread::sleep_until(next);
        return true;
    }
    void close() override {}
    double sampleRate() const override { return rate; }
    bool realtime() const override { return true; }
    double rate = 48000;
    Clock::time_point next;
};

int main() {
    const uint32_t frames = 48000 * 60, bytes = frames * 4;   // a minute of tone, sent as it plays
    std::vector<uint8_t> wav;
    auto put = [&](const char* s) { wav.insert(wav.end(), s, s + 4); };
    auto u32 = [&](uint32_t v) { for (int i = 0; i < 4; i++) wav.push_back((uint8_t)(v >> (8 * i))); };
    auto u16 = [&](uint16_t v) { wav.push_back((uint8_t)v); wav.push_back((uint8_t)(v >> 8)); };
    put("RIFF"); u32(36 + bytes); put("WAVE"); put("fmt "); u32(16); u16(1); u16(2); u32(48000); u32(48000 * 4); u16(4); u16(16); put("data"); u32(bytes);
    for (uint32_t i = 0; i < frames; i++) { const int16_t v = (int16_t)(10000 * std::sin(2 * 3.14159265358979 * 440 * i / 48000.0)); u16((uint16_t)v); u16((uint16_t)v); }

    dect2::netInit();   // Windows: sockets need WSAStartup first
    const dect2::sock_t s = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t n = sizeof a;
    int fails = 0;
    if (!(dect2::netgate::bind(s, (const sockaddr*)&a, sizeof a) == 0 && listen(s, 4) == 0 && getsockname(s, (sockaddr*)&a, &n) == 0)) { printf("FAIL server\n"); return 1; }
    std::atomic<bool> quit{false};
    std::thread server([&] {
        while (!quit) {
            if (dect2::sockWait(s, false, 20) <= 0) continue;
            const dect2::sock_t c = accept(s, nullptr, nullptr);
            char req[2048];
            dect2::sockRecv(c, req, sizeof req);
            const std::string head = "HTTP/1.0 200 OK\r\nContent-Type: audio/wav\r\nContent-Length: " + std::to_string(wav.size()) + "\r\nConnection: close\r\n\r\n";
            dect2::sockSend(c, head.data(), head.size());
            const auto t0 = Clock::now();
            const double burst = 2.0 * 48000 * 4;   // a station sends a couple of seconds at once, then keeps pace with the clock
            for (size_t at = 0; at < wav.size() && !quit;) {
                const double due = burst + std::chrono::duration<double>(Clock::now() - t0).count() * 48000 * 4;
                if ((double)at >= due) { std::this_thread::sleep_for(std::chrono::milliseconds(5)); continue; }
                if (dect2::sockWait(c, true, 20) <= 0) continue;
                const long long k = dect2::sockSend(c, wav.data() + at, std::min<size_t>(4096, wav.size() - at));
                if (k <= 0) break;
                at += (size_t)k;
            }
            dect2::sockClose(c);
        }
    });

    auto src = std::make_shared<WebStreamSource>();
    src->start("127.0.0.1:" + std::to_string(ntohs(a.sin_port)) + "/tone.wav");
    KaalmTxConfig c;
    c.profile = dect2::kaalm::widthProfileId(1, 1, dect2::kaalm::SignalVariant::Strong);
    c.slot[0].source = src;
    c.sampleRateHz = 48000;
    c.sinkFactory = [] { return std::unique_ptr<dect2::TxSink>(new PacedSink()); };
    KaalmTxController ctl;
    std::string err;
    if (!ctl.start(c, err)) { printf("FAIL start: %s\n", err.c_str()); fails++; }
    std::this_thread::sleep_for(std::chrono::seconds(25));
    const uint64_t silent = src->silenceFrames(), under = ctl.underruns();
    ctl.stop();
    src->stop();
    quit = true;
    server.join();
    dect2::sockClose(s);
    printf("25 s of a web stream on air: %llu frames of silence inserted, %llu gaps in the output (status %s)\n",
           (unsigned long long)silent, (unsigned long long)under, src->status().c_str());
    if (silent) { printf("FAIL silence inserted\n"); fails++; }
    if (under) { printf("FAIL output gaps\n"); fails++; }
    printf(fails ? "FAILED\n" : "ok\n");
    return fails ? 1 : 0;
}
