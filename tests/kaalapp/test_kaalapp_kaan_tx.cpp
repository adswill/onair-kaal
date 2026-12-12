// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// The transmitter's KAAN: KaalmTxController sends a 1 kHz tone to a WAV file (I and Q at 48 kHz); the I/Q read back is brought to 24 kHz and goes
// through kaan::Demodulator, which must lock and play the 1 kHz tone well above other frequencies. The signal must stay inside +-6.5 kHz.
#include "kaalm_tx.h"
#include "kaan/kaan.h"
#include "dect2/dsp/resampler.h"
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

class ToneSource : public IAudioSource {   // 1 kHz on both channels
public:
    size_t read(float* x, size_t frames) override {
        for (size_t i = 0; i < frames; i++, n_++) x[2 * i] = x[2 * i + 1] = (float)(0.3 * std::sin(2 * kPi * 1000 * (double)n_ / 48000));
        return frames;
    }
    int sampleRate() const override { return 48000; }
    int channels() const override { return 2; }
private:
    uint64_t n_ = 0;
};

int main() {
    const double sec = 6.0;
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("kaan_tx_test_" + std::to_string((long)std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(dir);
    const std::string path = (dir / "out.wav").string();
    KaalmTxConfig c;
    c.kind = TxKind::Kaan;
    c.slot[0].source = std::make_shared<ToneSource>();
    c.toWav = true;
    c.wavPath = path;
    c.seconds = sec;
    KaalmTxController tx;
    std::string err;
    CHECK(tx.start(c, err), "start: %s", err.c_str());
    for (int i = 0; i < 1500 && tx.running(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    tx.stop();
    std::printf("occupied width %.0f Hz\n", tx.occupiedHz());
    CHECK(std::fabs(tx.occupiedHz() - kaan::kChannelHz) < 1, "occupied width %.0f Hz", tx.occupiedHz());

    std::ifstream f(path, std::ios::binary);
    std::vector<char> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    f.close();
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    uint16_t ch = 0; uint32_t rate = 0, data = 0;
    if (b.size() >= 44) { std::memcpy(&ch, &b[22], 2); std::memcpy(&rate, &b[24], 4); std::memcpy(&data, &b[40], 4); }
    std::printf("WAV: %u channels, %u Hz, %.2f s, %s\n", ch, rate, data / 4.0 / 48000, tx.lastError().c_str());
    CHECK(ch == 2 && rate == 48000 && b.size() >= 44 + (size_t)data, "WAV format");
    CHECK(std::fabs(data / 4.0 / 48000 - sec) < 0.05, "WAV length %.2f s", data / 4.0 / 48000);
    if (fails) { std::printf("%d FAILED\n", fails); return 1; }

    std::vector<dect2::cf32> iq(data / 4);
    for (size_t i = 0; i < iq.size(); i++) {
        int16_t s[2];
        std::memcpy(s, &b[44 + 4 * i], 4);
        iq[i] = dect2::cf32(s[0] / 32768.f, s[1] / 32768.f);
    }

    // the spectrum at 48 kHz: almost all power inside +-6.5 kHz (averaged 480-point DFTs, 100 Hz bins, Hann window)
    {
        const int N = 480;
        std::vector<double> pw(N, 0.0), win(N);
        for (int i = 0; i < N; i++) win[i] = 0.5 - 0.5 * std::cos(2 * kPi * i / N);
        std::vector<std::complex<double>> tw(N);
        for (int i = 0; i < N; i++) tw[i] = std::polar(1.0, -2 * kPi * i / N);
        for (size_t o = 48000; o + N <= iq.size(); o += 4 * N) {   // skip the first second
            for (int k = 0; k < N; k++) {
                std::complex<double> s = 0;
                for (int i = 0; i < N; i++) s += (double)win[i] * std::complex<double>(iq[o + i]) * tw[(size_t)k * i % N];
                pw[k] += std::norm(s);
            }
        }
        double in = 0, out = 0;
        for (int k = 0; k < N; k++) {
            const double hz = (k < N / 2 ? k : k - N) * 48000.0 / N;
            (std::fabs(hz) <= 6500 ? in : out) += pw[k];
        }
        const double outDb = 10 * std::log10(out / (in + out) + 1e-30);
        std::printf("power outside +-6.5 kHz: %.1f dB of the total\n", outDb);
        CHECK(in > 0 && outDb < -30, "power outside +-6.5 kHz %.1f dB", outDb);
    }

    // 48 -> 24 kHz, then the KAAN receiver
    dect2::RationalResampler rs;
    CHECK(rs.configure(48000, kaan::kFs), "48 -> 24 kHz");
    std::vector<dect2::cf32> bb;
    rs.process(iq.data(), iq.size(), bb);
    kaan::Demodulator dem;
    std::vector<float> audio(bb.size());
    for (size_t o = 0; o < bb.size(); o += 2400) dem.process(bb.data() + o, std::min<size_t>(2400, bb.size() - o), audio.data() + o);
    const kaan::DemodStatus st = dem.status();
    std::printf("receiver: locked %d, offset %.1f Hz, SNR %.1f dB\n", st.locked ? 1 : 0, st.offsetHz, st.snrDb);
    CHECK(st.locked, "the receiver did not lock");
    // the last second: mostly 1 kHz
    const size_t n1 = audio.size(), n0 = n1 > 24000 ? n1 - 24000 : 0;
    auto tone = [&](double hz) {
        std::complex<double> s = 0;
        for (size_t i = n0; i < n1; i++) s += (double)audio[i] * std::polar(1.0, -2 * kPi * hz * (double)i / kaan::kFs);
        return std::abs(s) / (double)(n1 - n0);
    };
    const double t1k = tone(1000);
    double worst = 0;
    for (double hz : {200.0, 400.0, 700.0, 1500.0, 2000.0, 2500.0, 3000.0, 4000.0}) worst = std::max(worst, tone(hz));
    std::printf("audio: 1 kHz %.4f, strongest other %.4f\n", t1k, worst);
    CHECK(t1k > 0.01 && t1k > 20 * worst, "1 kHz %.4f, other %.4f", t1k, worst);
    if (fails) { std::printf("%d FAILED\n", fails); return 1; }
    std::printf("OK\n");
    return 0;
}
