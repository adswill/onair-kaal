// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// The transmitter's KAAL-AM (1.8 layout): KaalmTxController sends a tone, a station name and one picture to a WAV file; the I/Q read back goes
// through KaalAmDemodulator's block output into a KAAL-M decoder of kKaalAmBlockProfile, which must lock, read the name, get the picture and play
// stereo (left 400 Hz, right 1 kHz, as sent).
#include "kaal_am.h"
#include "kaalm_tx.h"
#include "dect2/kaalm/kaalm_decoder.h"
#include "dect2/dsp/fftutil.h"
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>

using namespace kaalapp;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)
constexpr double kPi = 3.14159265358979323846;

class ToneSource : public IAudioSource {
public:
    size_t read(float* x, size_t frames) override {
        for (size_t i = 0; i < frames; i++, n_++) { const double t = (double)n_ / 48000; x[2 * i] = (float)(0.3 * std::sin(2 * kPi * 400 * t)); x[2 * i + 1] = (float)(0.3 * std::sin(2 * kPi * 1000 * t)); }
        return frames;
    }
    int sampleRate() const override { return 48000; }
    int channels() const override { return 2; }
private:
    uint64_t n_ = 0;
};

int main() {
    const double sec = 12.0;
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("kaalam_tx_test_" + std::to_string((long)std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(dir);
    const std::string path = (dir / "out.wav").string();
    KaalmTxConfig c;
    c.kind = TxKind::KaalAm;
    c.slot[0].source = std::make_shared<ToneSource>();
    c.slot[0].name = "Radio Amber";
    c.slot[0].callsign = "AMBR";
    c.toWav = true;
    c.wavPath = path;
    c.seconds = sec;
    std::vector<uint8_t> pic;
    for (int i = 0; i < 900; i++) pic.push_back((uint8_t)(i * 13 + 5));
    KaalmTxController tx;
    tx.setPictures({pic});
    std::string err;
    CHECK(tx.start(c, err), "start: %s", err.c_str());
    for (int i = 0; i < 3000 && tx.running(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    tx.stop();

    std::ifstream f(path, std::ios::binary);
    std::vector<char> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    f.close();
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    uint16_t ch = 0, bits = 0; uint32_t rate = 0, data = 0;
    if (b.size() >= 44) { std::memcpy(&ch, &b[22], 2); std::memcpy(&rate, &b[24], 4); std::memcpy(&bits, &b[34], 2); std::memcpy(&data, &b[40], 4); }
    std::printf("WAV: %u channels, %u Hz, %u bits, %.2f s, %s\n", ch, rate, bits, data / 4.0 / 48000, tx.lastError().c_str());
    CHECK(ch == 2 && rate == 48000 && bits == 16 && b.size() >= 44 + (size_t)data, "WAV format");
    CHECK(std::fabs(data / 4.0 / 48000 - sec) < 0.05, "WAV length %.2f s", data / 4.0 / 48000);
    if (fails) { std::printf("%d FAILED\n", fails); return 1; }

    std::vector<dect2::cf32> iq(data / 4);
    for (size_t i = 0; i < iq.size(); i++) {
        int16_t s[2];
        std::memcpy(s, &b[44 + 4 * i], 4);
        iq[i] = dect2::cf32(s[0] / 32768.f, s[1] / 32768.f);
    }

    KaalAmDemodulator dem;
    dem.setBlock(true);
    std::vector<float> am;
    std::vector<dect2::cf32> bb;
    for (size_t o = 0; o < iq.size(); o += 4800) {
        dem.process(iq.data() + o, std::min<size_t>(4800, iq.size() - o), am);
        dem.takeBlock(bb);
    }
    CHECK(dem.locked(), "carrier not held");
    dect2::KaalmDecoder d((dect2::kaalm::ProfileId)kKaalAmBlockProfile);
    d.configure(48000);
    std::vector<float> dig;
    for (size_t o = 0; o < bb.size(); o += 4000) {
        d.feed(bb.data() + o, std::min<size_t>(4000, bb.size() - o));
        const std::vector<float> a = d.takeAudio();
        dig.insert(dig.end(), a.begin(), a.end());
    }
    dect2::KaalDecoderStatus st;
    d.status(st);
    std::printf("block: %s, frames ok %llu, name '%s', pictures %zu, audio %.1f s, %d channels\n", st.summary.c_str(), (unsigned long long)st.framesOk,
                d.stationName().c_str(), d.pictures().size(), dig.size() / 96000.0, d.audioChannels());
    CHECK(st.state == 2, "the block is not locked");
    CHECK(d.stationName() == "Radio Amber", "name '%s'", d.stationName().c_str());
    bool gotPic = false;
    for (const auto& p : d.pictures()) if (p.data == pic) gotPic = true;
    CHECK(gotPic, "picture not received (%zu)", d.pictures().size());
    CHECK(d.audioChannels() == 2 && dig.size() > 96000 * 2, "audio %zu", dig.size());
    if (dig.size() > 96000 * 2) {   // the last second: left mostly 400 Hz, right mostly 1 kHz
        auto tone = [&](int c2, double hz) {
            std::complex<double> s = 0;
            const size_t n1 = dig.size() / 2, n0 = n1 - 48000;
            for (size_t i = n0; i < n1; i++) s += (double)dig[2 * i + c2] * std::polar(1.0, -2 * kPi * hz * (double)i / 48000);
            return std::abs(s) / 48000.0;
        };
        const double l400 = tone(0, 400), l1k = tone(0, 1000), r400 = tone(1, 400), r1k = tone(1, 1000);
        std::printf("digital stereo: left 400 %.3f / 1k %.3f, right 400 %.3f / 1k %.3f\n", l400, l1k, r400, r1k);
        CHECK(l400 > 5 * l1k && r1k > 5 * r400, "not stereo");
    }

    // plain AM (the sidebands switched off): only the AM part goes out, nothing past +-8 kHz, and the occupied width says so
    {
        const std::string p2 = (dir / "plain.wav").string();
        std::filesystem::create_directories(dir);
        KaalmTxConfig c2 = c;
        c2.slot[0].source = std::make_shared<ToneSource>();
        c2.wavPath = p2;
        c2.seconds = 4.0;
        KaalmTxController t2;
        t2.setAmSidebands(false);
        CHECK(t2.start(c2, err), "start (plain): %s", err.c_str());
        for (int i = 0; i < 3000 && t2.running(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        const double occ = t2.occupiedHz();
        t2.stop();
        std::ifstream f2(p2, std::ios::binary);
        std::vector<char> b2((std::istreambuf_iterator<char>(f2)), std::istreambuf_iterator<char>());
        f2.close();
        std::filesystem::remove_all(dir, ec);
        const size_t n2 = b2.size() > 44 ? (b2.size() - 44) / 4 : 0;
        const int N = 4096;
        dect2::Fft fft(N);
        std::vector<dect2::cf32> buf(N);
        std::vector<double> psd(N, 0.0);
        for (size_t o = 48000; o + N < n2; o += N) {
            for (int k = 0; k < N; k++) {
                int16_t s[2];
                std::memcpy(s, &b2[44 + 4 * (o + (size_t)k)], 4);
                const double w = 0.5 - 0.5 * std::cos(2 * kPi * k / N);
                buf[(size_t)k] = dect2::cf32((float)(s[0] / 32768.0 * w), (float)(s[1] / 32768.0 * w));
            }
            fft.forward(buf.data());
            for (int k = 0; k < N; k++) psd[(size_t)k] += std::norm(buf[(size_t)k]);
        }
        double car = psd[0], outside = 0;
        for (int k = 0; k < N; k++) { const double hz = (k < N / 2 ? k : k - N) * 48000.0 / N; if (std::fabs(hz) > 8000) outside = std::max(outside, psd[(size_t)k]); }
        const double db = 10 * std::log10(outside / (car + 1e-30) + 1e-30);
        std::printf("plain AM: %.1f s, strongest past 8 kHz %.0f dB under the carrier, occupied %.1f kHz\n", n2 / 48000.0, db, occ / 1000);
        CHECK(n2 > 48000 * 3, "plain AM: no signal");
        CHECK(db < -70, "plain AM: the sidebands are still there (%.0f dB)", db);
        CHECK(std::fabs(occ - kKaalAmPlainWidthHz) < 1, "plain AM: occupied %.0f Hz", occ);
    }
    if (fails) { std::printf("%d FAILED\n", fails); return 1; }
    std::printf("OK\n");
    return 0;
}
