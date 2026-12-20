// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KAMS transmitter: KaalmTxController (kind Kams) sends two queued messages with a callsign, a speed and an audio offset to a WAV file; the receive lane of
// AutoReceiver (mode 8) reads the same text and callsign back, in order, at the offset. Sending while not running is refused.
#include "auto_rx.h"
#include "kaalm_tx.h"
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
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)

int main() {
    const std::filesystem::path p = std::filesystem::temp_directory_path() / ("kams_tx_" + std::to_string((long)std::chrono::steady_clock::now().time_since_epoch().count()) + ".wav");
    KaalmTxController tx;
    CHECK(!tx.sendKams("too early"), "queued while not running");
    KaalmTxConfig c;
    c.kind = TxKind::Kams; c.toWav = true; c.wavPath = p.string(); c.seconds = 14;
    c.kamsProfile = 2; c.kamsOffsetHz = 300; c.kamsCall = "LY1KA";
    std::string err;
    CHECK(tx.start(c, err), "start: %s", err.c_str());
    CHECK(tx.sendKams("CQ CQ de LY1KA test") && tx.sendKams("second message"), "send");
    for (int i = 0; i < 3000 && tx.running(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    tx.stop();
    CHECK(tx.kamsSent().size() == 2 && tx.kamsSent()[0].text == "CQ CQ de LY1KA test", "sent log %zu", tx.kamsSent().size());
    CHECK(std::fabs(tx.occupiedHz() - 2500) < 1, "width %.0f", tx.occupiedHz());
    std::ifstream f(p, std::ios::binary);
    const std::vector<char> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    f.close();
    std::error_code ec; std::filesystem::remove(p, ec);
    std::vector<dect2::cf32> iq;
    for (size_t at = 44; at + 4 <= b.size(); at += 4) { int16_t s[2]; std::memcpy(s, &b[at], 4); iq.emplace_back(s[0] / 32768.f, s[1] / 32768.f); }
    std::mt19937 g(3); std::normal_distribution<float> nd(0.f, 0.004f);
    for (auto& v : iq) v += dect2::cf32(nd(g), nd(g));
    AutoReceiver rx;
    rx.setSilent(true); rx.setMode(8);
    rx.configure(48000);
    for (size_t at = 0; at < iq.size(); at += 4096) rx.feed(&iq[at], std::min<size_t>(4096, iq.size() - at));
    const std::vector<dect2::cf32> z(48000 * 2);
    rx.feed(z.data(), z.size());
    const AutoView v = rx.view();
    CHECK(v.kams.count() == 2, "%zu messages", v.kams.count());
    if (v.kams.count() == 2) {
        const auto& m = *v.kams.msgs;
        CHECK(m[0].call == "LY1KA" && m[0].text == "CQ CQ de LY1KA test" && m[0].speed == 2 && std::fabs(m[0].freqHz - 300) < 40, "first: '%s' '%s' %d %.0f", m[0].call.c_str(), m[0].text.c_str(), m[0].speed, m[0].freqHz);
        CHECK(m[1].call == "LY1KA" && m[1].text == "second message", "second: '%s' '%s'", m[1].call.c_str(), m[1].text.c_str());
    }
    std::printf(fails ? "FAILED\n" : "ok\n");
    return fails ? 1 : 0;
}
