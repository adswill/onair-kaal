// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The rtl_tcp input of the onair-kaal app (KaalRtlInput) against a fake rtl_tcp server: the RTL0 greeting (R820T, 29 gains), the five-byte commands
// the client sends (frequency, rate, gain, ppm, live changes), and 8-bit IQ of a KAAL v4 transmission (240 kHz, a 1500 Hz carrier offset) that the
// decoder behind it must lock to and read the beacon callsign from.
#include "../../core/src/net/tcp_client.h"
#include "dect2/kaal/kaal_rtl_input.h"
#include "dect2/kaal/kaal_txgen.h"
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>
using namespace dect2;
#include "../common/test_util.h"

namespace {

// A fake rtl_tcp server on an ephemeral loopback port. It sends the RTL0 greeting, records every five-byte command it receives, and streams
// the bytes in `iq` over and over, 48000 bytes every 20 ms (24000 samples: five times real time at 240 kHz).
class FakeServer {
public:
    int port = 0;
    std::vector<unsigned char> iq;   // filled by the test before start()

    bool start() {
        netInit();
        listener_ = socket(AF_INET, SOCK_STREAM, 0);
        if (listener_ == kBadSock) return false;
        const int yes = 1;
        setsockopt(listener_, SOL_SOCKET, SO_REUSEADDR, (const char*)&yes, sizeof yes);
        sockaddr_in where{};
        where.sin_family = AF_INET;
        where.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        where.sin_port = 0;
        if (bind(listener_, (sockaddr*)&where, sizeof where) != 0 || listen(listener_, 2) != 0) return false;
        socklen_t size = sizeof where;
        getsockname(listener_, (sockaddr*)&where, &size);
        port = ntohs(where.sin_port);
        worker_ = std::thread([this] { serve(); });
        return true;
    }
    // has the client sent this command (code byte) with this value?
    bool received(int code, uint32_t value) {
        std::lock_guard<std::mutex> guard(lock_);
        for (const Command& c : log_) if (c.code == code && c.value == value) return true;
        return false;
    }
    // has the client sent this command with any value?
    bool receivedAny(int code) {
        std::lock_guard<std::mutex> guard(lock_);
        for (const Command& c : log_) if (c.code == code) return true;
        return false;
    }
    bool waitFor(int code, uint32_t value, int timeoutMs = 4000) {
        for (int waited = 0; waited < timeoutMs; waited += 10) {
            if (received(code, value)) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return false;
    }
    void halt() {
        running_ = false;
        if (worker_.joinable()) worker_.join();
        if (listener_ != kBadSock) sockClose(listener_);
    }

private:
    struct Command { int code; uint32_t value; };

    // pulls whatever commands the client has sent into the log; false when the client has gone
    bool readCommands(sock_t client, std::vector<unsigned char>& partial) {
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(client, &readable);
        timeval now{0, 0};
        if (select((int)client + 1, &readable, nullptr, nullptr, &now) <= 0) return true;
        unsigned char buf[256];
        const long long got = sockRecv(client, buf, sizeof buf);
        if (got <= 0) return false;
        partial.insert(partial.end(), buf, buf + got);
        size_t used = 0;
        for (; partial.size() - used >= 5; used += 5) {
            const unsigned char* p = partial.data() + used;
            const uint32_t value = ((uint32_t)p[1] << 24) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 8) | (uint32_t)p[4];
            std::lock_guard<std::mutex> guard(lock_);
            log_.push_back({p[0], value});
        }
        partial.erase(partial.begin(), partial.begin() + used);
        return true;
    }
    void serve() {
        constexpr size_t kBlock = 48000;
        while (running_) {
            fd_set readable;
            FD_ZERO(&readable);
            FD_SET(listener_, &readable);
            timeval wait{0, 100000};
            if (select((int)listener_ + 1, &readable, nullptr, nullptr, &wait) <= 0) continue;
            const sock_t client = accept(listener_, nullptr, nullptr);
            if (client == kBadSock) continue;
            sockSendAll(client, kGreeting, sizeof kGreeting);
            std::vector<unsigned char> partial;
            size_t at = 0;
            while (running_ && !iq.empty()) {
                if (!readCommands(client, partial)) break;
                if (at + kBlock > iq.size()) at = 0;
                if (!sockSendAll(client, iq.data() + at, kBlock)) break;
                at += kBlock;
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            sockShutdown(client);
            sockClose(client);
        }
    }

    static constexpr unsigned char kGreeting[12] = {'R', 'T', 'L', '0', 0, 0, 0, 5, 0, 0, 0, 29};   // R820T tuner, 29 gain steps
    sock_t listener_ = kBadSock;
    std::atomic<bool> running_{true};
    std::thread worker_;
    std::mutex lock_;
    std::vector<Command> log_;
};

}  // namespace

int main() {
    const double rate = 240000;
    TxRequest r;
    r.modeId = "kaal";
    r.callsign = "ly2abc";
    r.grid = "KO24pq";
    r.lat = 54.687; r.lon = 25.279;
    r.text = "KAAL app receive test";
    r.opt["kaal.frame"] = 4;
    r.opt["kaal.powerDbm"] = 30;
    r.pullAudio = [&](float* st, int n) { for (int i = 0; i < 2 * n; i++) st[i] = 0; return n; };
    std::string err;
    auto gen = makeKaalTxGenerator(r, rate, err);
    CHECK(gen != nullptr, "generator: %s", err.c_str());
    if (!gen) return testSummary("kaalapp_rtl");

    FakeServer srv;
    {   // 8 s of IQ, a 1500 Hz offset, scaled to under half of the 8-bit range
        const size_t n = (size_t)(rate * 8);
        std::vector<cf32> blk(24000), all;
        all.reserve(n + blk.size());
        double ph = 0;
        float peak = 0;
        while (all.size() < n) {
            gen->generate(blk.data(), blk.size());
            for (auto& v : blk) {
                v *= cf32((float)std::cos(ph), (float)std::sin(ph));
                ph += 2 * 3.141592653589793 * 1500.0 / rate;
                peak = std::max(peak, std::max(std::fabs(v.real()), std::fabs(v.imag())));
            }
            all.insert(all.end(), blk.begin(), blk.end());
        }
        const float k = peak > 0 ? 0.45f / peak : 1.f;
        srv.iq.resize(all.size() * 2);
        for (size_t i = 0; i < all.size(); i++) {
            srv.iq[2 * i] = (unsigned char)std::lround(127.5f + 127.5f * k * all[i].real());
            srv.iq[2 * i + 1] = (unsigned char)std::lround(127.5f + 127.5f * k * all[i].imag());
        }
    }
    CHECK(srv.start() && srv.port, "fake server");
    if (!srv.port) return testSummary("kaalapp_rtl");

    KaalRtlInput in;
    in.decoder().setSilent(true);
    KaalRtlConfig c;
    c.host = "127.0.0.1";
    c.port = srv.port;
    c.freqHz = 144.8e6;
    c.sampleRate = rate;
    c.gainDb = 29.7;
    c.ppm = 12;
    c.directSampling = 2;
    c.upconverterHz = 100e6;   // ignored while direct sampling is on
    c.freqHz = 7.1e6;
    CHECK(!in.connected(), "not connected before connect()");
    CHECK(in.connect(c, err), "connect: %s", err.c_str());
    CHECK(in.connected(), "connected");
    CHECK(srv.waitFor(0x01, 7100000), "HF frequency command (direct sampling, no upconverter offset)");
    CHECK(srv.waitFor(0x09, 2), "direct sampling command (Q branch)");
    CHECK(srv.waitFor(0x02, 240000), "sample rate command");
    CHECK(srv.waitFor(0x05, 12), "ppm command");
    for (int i = 0; i < 300 && !srv.receivedAny(0x04); i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(srv.receivedAny(0x04), "gain command");

    CHECK(in.setDirectSampling(0, err), "direct sampling off: %s", err.c_str());
    CHECK(srv.waitFor(0x09, 0), "direct sampling off command");
    CHECK(srv.waitFor(0x01, 107100000), "upconverter: frequency + 100 MHz");
    CHECK(in.setUpconverter(125e6, err), "setUpconverter: %s", err.c_str());
    CHECK(srv.waitFor(0x01, 132100000), "live upconverter offset change");
    CHECK(in.setUpconverter(0, err), "offset 0: %s", err.c_str());
    CHECK(in.setFrequency(145.5e6, err), "setFrequency: %s", err.c_str());
    CHECK(srv.waitFor(0x01, 145500000), "live frequency command");
    CHECK(in.setPpm(-7, err), "setPpm: %s", err.c_str());
    CHECK(srv.waitFor(0x05, (uint32_t)-7), "live ppm command");
    CHECK(in.setFrequency(144.8e6, err), "setFrequency back: %s", err.c_str());

    KaalRtlStatus st;
    for (int i = 0; i < 300; i++) {
        st = in.status();
        if (st.rx.state == 2 && st.rx.beaconValid) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    printf("samples %llu, state %d, cfo %.1f Hz, snr %.1f dB, beacon %d '%s' '%s', frames %llu/%llu\n", (unsigned long long)st.samples, st.rx.state,
           st.rx.cfoHz, (double)st.rx.snrDb, (int)st.rx.beaconValid, st.rx.callsign.c_str(), st.rx.grid.c_str(), (unsigned long long)st.rx.framesOk,
           (unsigned long long)st.rx.framesBad);
    CHECK(st.state == KaalRtlStatus::Streaming, "streaming");
    CHECK(st.samples > 100000, "samples delivered %llu", (unsigned long long)st.samples);
    CHECK(st.rx.state == 2, "locked");
    CHECK(std::fabs(st.rx.cfoHz - 1500) < 60, "carrier offset %.1f", st.rx.cfoHz);
    CHECK(st.rx.beaconValid && st.rx.callsign == "LY2ABC", "beacon callsign '%s'", st.rx.callsign.c_str());

    std::vector<float> sp;
    uint64_t seq = 0;
    CHECK(in.spectrum(sp, seq) && sp.size() == 8192 && seq > 0, "spectrum of 8192 bins");

    in.disconnect();
    CHECK(!in.connected(), "disconnected");
    srv.halt();
    return testSummary("kaalapp_rtl");
}
