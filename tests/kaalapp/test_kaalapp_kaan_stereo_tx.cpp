// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// The transmitter's KAAN stereo: KaalmTxController sends 1 kHz on the left and 3 kHz on the right to a WAV file (I and Q at 48 kHz). Read back, the
// receive lane (KaanWideDemodulator, the one the app listens with) must lock and give each tone back on its own side, at its level, the other side
// clean; the signal must keep inside its 37.85 kHz channel.
#include "kaalm_tx.h"
#include "kaan_data.h"
#include "kaan_wide.h"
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

class TwoTones : public IAudioSource {   // 1 kHz left, 3 kHz right
public:
    size_t read(float* x, size_t frames) override {
        for (size_t i = 0; i < frames; i++, n_++) {
            const double t = (double)n_ / 48000;
            x[2 * i] = (float)(0.3 * std::sin(2 * kPi * 1000 * t));
            x[2 * i + 1] = (float)(0.2 * std::sin(2 * kPi * 3000 * t));
        }
        return frames;
    }
    int sampleRate() const override { return 48000; }
    int channels() const override { return 2; }
private:
    uint64_t n_ = 0;
};

// amplitude of hz in x[0], x[2], ... (one side of interleaved stereo), n frames from 'from'
static double level(const std::vector<float>& lr, int side, size_t from, size_t n, double hz) {
    std::complex<double> s = 0;
    for (size_t i = 0; i < n; i++) s += (double)lr[2 * (from + i) + (size_t)side] * std::polar(1.0, -2 * kPi * hz * (double)i / 48000);
    return 2 * std::abs(s) / (double)n;
}

int main() {
    const double sec = 9.0;
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("kaan_stereo_tx_test_" + std::to_string((long)std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(dir);
    const std::string path = (dir / "out.wav").string();
    KaalmTxConfig c;
    c.kind = TxKind::KaanStereo;
    c.slot[0].source = std::make_shared<TwoTones>();
    c.toWav = true;
    c.wavPath = path;
    c.seconds = sec;
    c.slot[0].name = "Stereo Test";
    c.slot[0].callsign = "LY3ST";
    c.nowPlayingFn = [] { return std::string("Two - Tones"); };
    KaalmTxController tx;
    std::string err;
    CHECK(tx.start(c, err), "start: %s", err.c_str());
    for (int i = 0; i < 2000 && tx.running(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    tx.stop();
    CHECK(std::fabs(tx.occupiedHz() - kaan::kStereoChannelHz) < 1, "occupied width %.0f Hz", tx.occupiedHz());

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
    std::vector<std::complex<float>> iq(data / 4);
    for (size_t i = 0; i < iq.size(); i++) { int16_t s[2]; std::memcpy(s, &b[44 + 4 * i], 4); iq[i] = std::complex<float>(s[0] / 32768.f, s[1] / 32768.f); }

    {   // the channel: almost all power within +-18.925 kHz (from 3 s: the sender starts with about 1.5 s of silence)
        const int N = 4800;   // 10 Hz bins
        double in = 0, out = 0;
        for (size_t o = 3 * 48000; o + N <= iq.size(); o += 4 * N)
            for (int k = 0; k < N; k++) {
                std::complex<double> s = 0;
                if (k % 8) continue;   // every 80 Hz is enough to see where the power is
                for (int i = 0; i < N; i++) s += std::complex<double>(iq[o + (size_t)i]) * (0.5 - 0.5 * std::cos(2 * kPi * i / N)) * std::polar(1.0, -2 * kPi * k * i / N);
                const double hz = (k < N / 2 ? k : k - N) * 10.0;
                (std::fabs(hz) <= 19500 ? in : out) += std::norm(s);
            }
        std::printf("power outside +-19.5 kHz: %.1f dB\n", 10 * std::log10(out / in + 1e-30));
        CHECK(out < in * 1e-3, "power outside the channel %.1f dB", 10 * std::log10(out / in + 1e-30));
    }

    KaanWideDemodulator dem;
    CHECK(dem.configure(48000), "receive lane at 48 kHz");
    dem.setListen(true);
    std::vector<float> lr;
    KaanDataReceiver text;   // the station's name and the song, sent next to the sound
    std::vector<uint8_t> pk;
    for (size_t o = 0; o < iq.size(); o += 4800) { dem.process(iq.data() + o, std::min<size_t>(4800, iq.size() - o), lr); while (dem.takePacket(pk)) text.take(pk); }
    const KaanWideStatus st = dem.status();
    std::printf("data: '%s' '%s' '%s'\n", text.name.c_str(), text.callsign.c_str(), text.song.c_str());
    CHECK(text.name == "Stereo Test" && text.callsign == "LY3ST" && text.song == "Two - Tones", "the station's text did not arrive");
    std::printf("receiver: locked %d, SNR %.1f dB, %.2f s of sound\n", st.locked, st.snrDb, lr.size() / 2 / 48000.0);
    CHECK(st.locked, "the receiver locks");
    const size_t n = 48000, from = lr.size() / 2 > 2 * n ? lr.size() / 2 - 2 * n : 0;   // the last two seconds but one
    CHECK(lr.size() / 2 >= from + n, "sound %.2f s", lr.size() / 2 / 48000.0);
    if (fails) { std::printf("%d FAILED\n", fails); return 1; }
    const double l1 = level(lr, 0, from, n, 1000), r3 = level(lr, 1, from, n, 3000), l3 = level(lr, 0, from, n, 3000), r1 = level(lr, 1, from, n, 1000);
    std::printf("left 1 kHz %.3f (sent 0.300), right 3 kHz %.3f (sent 0.200), crosstalk %.1f / %.1f dB\n", l1, r3, 20 * std::log10(l3 / l1 + 1e-12), 20 * std::log10(r1 / r3 + 1e-12));
    CHECK(std::fabs(l1 - 0.3) < 0.03, "left level %.3f", l1);
    CHECK(std::fabs(r3 - 0.2) < 0.02, "right level %.3f", r3);
    CHECK(l3 < 0.01 * l1 && r1 < 0.01 * r3, "the sides stay apart (%.4f, %.4f)", l3, r1);
    {   // what is left on the left once the 1 kHz tone is taken out: noise and distortion
        double e = 0, s = 0;
        std::complex<double> a = 0;
        for (size_t i = 0; i < n; i++) a += (double)lr[2 * (from + i)] * std::polar(1.0, -2 * kPi * 1000 * (double)i / 48000);
        a *= 2.0 / (double)n;
        for (size_t i = 0; i < n; i++) {
            const double fit = (a * std::polar(1.0, 2 * kPi * 1000 * (double)i / 48000)).real(), v = lr[2 * (from + i)];
            e += (v - fit) * (v - fit); s += fit * fit;
        }
        std::printf("left: signal to noise and distortion %.1f dB\n", 10 * std::log10(s / e));
        CHECK(s > 1000 * e, "left SINAD %.1f dB", 10 * std::log10(s / e));
    }
    if (fails) { std::printf("%d FAILED\n", fails); return 1; }
    std::printf("OK\n");
    return 0;
}
