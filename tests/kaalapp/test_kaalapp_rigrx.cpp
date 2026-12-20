// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Receiving KAAL-HF from a sound card: the audio of a KAAL-HF broadcast (the real part, as a radio's audio output gives it) goes through
// AudioToIq and the receiver, from a WAV file standing in for the sound card.
#include "rig_rx.h"
#include "kaalm_tx.h"
#include "rig_settings.h"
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
static const std::string kText = "Through the sound card.";

static std::vector<char> readAll(const std::filesystem::path& p) { std::ifstream f(p, std::ios::binary); return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()}; }

// a mono 16-bit 48 kHz WAV
static void writeMono(const std::filesystem::path& p, const std::vector<float>& x) {
    std::vector<char> b(44 + x.size() * 2);
    auto u32 = [&](size_t at, uint32_t v) { std::memcpy(&b[at], &v, 4); };
    auto u16 = [&](size_t at, uint16_t v) { std::memcpy(&b[at], &v, 2); };
    std::memcpy(&b[0], "RIFF", 4); u32(4, (uint32_t)(36 + x.size() * 2)); std::memcpy(&b[8], "WAVEfmt ", 8); u32(16, 16); u16(20, 1); u16(22, 1); u32(24, 48000); u32(28, 96000); u16(32, 2); u16(34, 16);
    std::memcpy(&b[36], "data", 4); u32(40, (uint32_t)(x.size() * 2));
    for (size_t i = 0; i < x.size(); i++) { const int16_t s = (int16_t)std::lround(std::max(-1.f, std::min(1.f, x[i])) * 32000.f); std::memcpy(&b[44 + i * 2], &s, 2); }
    std::ofstream f(p, std::ios::binary); f.write(b.data(), (std::streamsize)b.size());
}

int main() {
    const auto dir = std::filesystem::temp_directory_path();
    const auto iqWav = dir / ("rigrx_iq_" + std::to_string((long)std::chrono::steady_clock::now().time_since_epoch().count()) + ".wav");
    const auto cardWav = dir / (iqWav.stem().string() + "_card.wav");
    {   // what a KAAL-HF broadcast puts out
        KaalmTxController tx;
        KaalmTxConfig c;
        c.kind = TxKind::KaalHf; c.hfSpeed = 2; c.toWav = true; c.wavPath = iqWav.string(); c.seconds = 40;
        c.slot[0].callsign = "KAAL1"; c.slot[0].name = "Card Radio";
        std::string err;
        tx.setHfText(kText);
        CHECK(tx.start(c, err), "start: %s", err.c_str());
        for (int i = 0; i < 3000 && tx.running(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        tx.stop();
        const std::vector<char> b = readAll(iqWav);
        std::vector<float> real;
        for (size_t at = 44; at + 4 <= b.size(); at += 4) { int16_t s[2]; std::memcpy(s, &b[at], 4); real.push_back(s[0] / 32768.f); }   // the radio takes the real part
        CHECK(real.size() > 48000 * 30, "WAV length %zu", real.size());
        real.resize(real.size() + 48000 * 2);
        std::mt19937 g(5); std::normal_distribution<float> nd(0, 0.005f);
        for (auto& v : real) v += nd(g);
        writeMono(cardWav, real);
    }
    std::error_code ec; std::filesystem::remove(iqWav, ec);

    {   // AudioToIq keeps the positive side and drops the mirror image
        AudioToIq h;
        std::vector<float> x(48000);
        for (size_t i = 0; i < x.size(); i++) x[i] = (float)std::cos(2 * M_PI * 1000.0 * (double)i / 48000.0);
        std::vector<std::complex<float>> y;
        h.process(x.data(), x.size(), y);
        std::complex<double> pos = 0, neg = 0;
        for (size_t i = 4800; i < y.size(); i++) { pos += std::complex<double>(y[i]) * std::polar(1.0, -2 * M_PI * 1000.0 * (double)i / 48000.0); neg += std::complex<double>(y[i]) * std::polar(1.0, 2 * M_PI * 1000.0 * (double)i / 48000.0); }
        const double rej = 20 * std::log10(std::abs(pos) / std::max(1e-9, std::abs(neg)));
        std::printf("image rejection at 1 kHz: %.1f dB\n", rej);
        CHECK(rej > 40, "image rejection %.1f dB", rej);
    }

    CardListener card;
    std::string err;
    CHECK(card.start("file:" + cardWav.string(), false, err), "start card: %s", err.c_str());
    for (int i = 0; i < 1500 && !card.finished(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(card.finished(), "the file was not read to its end");
    card.flush();
    const AutoView v = card.view();
    std::printf("card: %.0f s, kind %d, %zu messages, '%s'\n", card.seconds(), (int)v.kind, v.hf.texts.size(), v.hf.texts.empty() ? "" : v.hf.texts[0].c_str());
    CHECK(v.hf.texts.size() == 1 && v.hf.texts[0] == kText, "the message was not received");
    CHECK(v.kind == AutoKind::Music && v.stationName == "Card Radio" && v.callsign == "KAAL1", "the station");
    CHECK(card.peak() >= 0.f, "peak");
    card.stop();
    CHECK(!card.running(), "stopped");
    std::filesystem::remove(cardWav, ec);

    {   // the frequency the Radio tab shows
        CHECK(std::fabs(rigShownHz(7100000, 1600, true) - 7101600) < 1e-6, "centre shown");
        CHECK(std::fabs(rigShownHz(7100000, 1600, false) - 7100000) < 1e-6, "dial shown");
        CHECK(std::fabs(rigDialFor(7101600, 1600, true) - 7100000) < 1e-6, "dial from the centre");
        CHECK(std::fabs(rigAudioCentreHz(true, rigSendPlan(true, 6000)) - 1600) < 1e-6, "audio-band centre");
        const RigSendPlan p = rigSendPlan(false, 10000);
        CHECK(std::fabs(rigAudioCentreHz(false, p) - p.shiftHz) < 1e-6, "centred signal's centre is its shift");
    }
    if (fails) { std::printf("%d FAILED\n", fails); return 1; }
    std::printf("all good\n");
    return 0;
}
