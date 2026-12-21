// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// KAAN-TV in the app: KaalmTxController sends a made-up video (moving colour bars) with 1 kHz on the left and 3 kHz on the right to a WAV
// file at 512 kHz. Read back through AutoReceiver (the receiver the Listen page uses), the TV lane must take over, name the station, show the
// bars (frames through TvFrames) and play both tones. Also: a picture fitted into the TV picture (turned, with bars) and the data blocks.
#include "auto_rx.h"
#include "dect2/dsp/resampler.h"
#include "kaalm_tx.h"
#include "tv_link.h"
#include "video_file.h"
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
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

// eight colour bars across, drifting slowly, 640 x 360 (landscape)
static void bars(double t, int w, int h, std::vector<uint8_t>& bgra) {
    static const uint8_t c[8][3] = {{255, 255, 255}, {0, 255, 255}, {255, 255, 0}, {0, 255, 0}, {255, 0, 255}, {0, 0, 255}, {255, 0, 0}, {0, 0, 0}};   // B G R
    bgra.resize((size_t)w * h * 4);
    const int shift = (int)(t * 20) % w;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const uint8_t* k = c[((x + shift) % w) * 8 / w];
            uint8_t* p = &bgra[((size_t)y * w + x) * 4];
            p[0] = k[0]; p[1] = k[1]; p[2] = k[2]; p[3] = 255;
        }
}
class Bars : public VideoSource {
public:
    int width() const override { return 640; }
    int height() const override { return 360; }
    bool next(double t, int w, int h, uint8_t* yuv) override { bars(t, 640, 360, px_); fitPicture(px_.data(), 640, 360, 640 * 4, 0, w, h, yuv); return true; }
    bool rewind() override { return true; }
private:
    std::vector<uint8_t> px_;
};

static double level(const std::vector<int16_t>& m, size_t from, size_t n, double hz) {
    std::complex<double> s = 0;
    for (size_t i = 0; i < n; i++) s += (double)m[from + i] / 32768.0 * std::polar(1.0, -2 * kPi * hz * (double)i / 48000);
    return 2 * std::abs(s) / (double)n;
}

static void pictures() {
    // 4 x 2, left half red, right half blue, turned 90 degrees: upright it is 2 x 4, red on top
    std::vector<uint8_t> px(4 * 2 * 4);
    for (int y = 0; y < 2; y++) for (int x = 0; x < 4; x++) { uint8_t* p = &px[((size_t)y * 4 + x) * 4]; p[0] = x < 2 ? 0 : 255; p[1] = 0; p[2] = x < 2 ? 255 : 0; p[3] = 255; }
    std::vector<uint8_t> yuv(64 * 64 * 3 / 2);
    fitPicture(px.data(), 4, 2, 16, 90, 64, 64, yuv.data());   // upright 2 x 4 in 64 x 64: 32 wide, bars left and right
    const uint8_t* v = yuv.data() + 64 * 64 + 32 * 32;   // V (red) plane, 32 x 32
    CHECK(yuv[0] == 0 && yuv[63] == 0, "the bars are black (%d, %d)", yuv[0], yuv[63]);
    CHECK(v[2 * 32 + 16] > 200 && v[30 * 32 + 16] < 120, "red on top after the turn (%d top, %d bottom)", v[2 * 32 + 16], v[30 * 32 + 16]);
    fitPicture(px.data(), 4, 2, 16, 270, 64, 64, yuv.data());
    CHECK(v[2 * 32 + 16] < 120 && v[30 * 32 + 16] > 200, "turned the other way: red at the bottom (%d top, %d bottom)", v[2 * 32 + 16], v[30 * 32 + 16]);
    // the data blocks: a 300-byte packet in five blocks; one lost drops it, the next packet comes through
    TvDataCutter cut;
    std::vector<uint8_t> a(300), b(10, 7);
    for (size_t i = 0; i < a.size(); i++) a[i] = (uint8_t)i;
    cut.add(a); cut.add(b); cut.add(a);
    CHECK(cut.waiting() == 11, "blocks %zu", cut.waiting());
    TvDataJoiner join;
    std::vector<uint8_t> got;
    int whole = 0;
    for (int i = 0; i < 5; i++) if (join.take(cut.next(), got)) { whole++; CHECK(got == a, "the first packet"); }
    if (join.take(cut.next(), got)) { whole++; CHECK(got == b, "the second packet"); }
    cut.next();   // lost
    for (int i = 0; i < 4; i++) if (join.take(cut.next(), got)) whole++;
    CHECK(whole == 2, "whole packets %d (the one with a lost block must not come out)", whole);
    VideoFile f;
    std::string err;
    CHECK(!f.open("/no/such/video.mp4", err) && !err.empty(), "a missing video says so");
}

// A narrower profile through the same chain: controller -> WAV at the profile's own rate -> up to 512 kS/s (what the radio delivers) -> AutoReceiver.
static void profileRun(int prof) {
    const double sec = 6.0, fs = kaan::tvFs(prof);
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("kaan_tv_prof_" + std::to_string(prof) + "_" + std::to_string((long)std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(dir);
    const std::string path = (dir / "out.wav").string();
    KaalmTxConfig c;
    c.kind = TxKind::KaanTv;
    c.tvProfile = prof;
    c.tvVideo = std::make_shared<Bars>();
    c.slot[0].source = std::make_shared<TwoTones>();
    c.toWav = true; c.wavPath = path; c.seconds = sec;
    c.slot[0].name = "TV Test"; c.slot[0].callsign = "LY3TV";
    KaalmTxController tx;
    std::string err;
    CHECK(tx.start(c, err), "profile %d start: %s", prof, err.c_str());
    for (int i = 0; i < 3000 && tx.running(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    tx.stop();
    CHECK(std::fabs(tx.occupiedHz() - kaan::tvChannelHz(prof)) < 1, "profile %d occupied width %.0f Hz", prof, tx.occupiedHz());
    std::ifstream fi(path, std::ios::binary);
    std::vector<char> bytes((std::istreambuf_iterator<char>(fi)), std::istreambuf_iterator<char>());
    fi.close();
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    uint16_t ch = 0; uint32_t rate = 0, data = 0;
    if (bytes.size() >= 44) { std::memcpy(&ch, &bytes[22], 2); std::memcpy(&rate, &bytes[24], 4); std::memcpy(&data, &bytes[40], 4); }
    CHECK(ch == 2 && std::fabs((double)rate - fs) < 1 && bytes.size() >= 44 + (size_t)data, "profile %d WAV format (%u Hz)", prof, rate);
    if (bytes.size() < 44 + (size_t)data || data < 4) return;
    std::vector<dect2::cf32> iq(data / 4), x;
    for (size_t i = 0; i < iq.size(); i++) { int16_t s[2]; std::memcpy(s, &bytes[44 + 4 * i], 4); iq[i] = dect2::cf32(s[0] / 32768.f, s[1] / 32768.f); }
    dect2::RationalResampler up;
    CHECK(up.configure(fs, 512000), "profile %d resampler", prof);
    up.process(iq.data(), iq.size(), x);
    AutoReceiver rx;
    rx.setAsync(true);
    rx.configure(512000);
    rx.setSilent(true);
    std::vector<int16_t> mono;
    rx.setAudioTap([&](const int16_t* s, size_t n) { mono.insert(mono.end(), s, s + n); });
    const std::shared_ptr<TvFrames> frames = rx.tvFrames();
    std::vector<uint8_t> yuv;
    kaan::TvShape shape = kaan::TvShape::Portrait;
    uint64_t seq = 0, seq0 = 0;
    int shown = 0, badSize = 0;
    for (size_t o = 0; o < x.size(); o += 10240) {
        rx.feed(x.data() + o, std::min<size_t>(10240, x.size() - o));
        if (frames->current(yuv, shape, seq, TvFrames::Clock::now() + std::chrono::hours(1))) {
            shown += (int)(seq - seq0); seq0 = seq;
            if (shape != kaan::TvShape::Landscape || yuv.size() != kaan::tvFrameBytes(shape, prof) || frames->profile() != prof) badSize++;
        }
    }
    const auto v = rx.viewShared();
    std::printf("profile %d: tv %d, '%s' '%s', %s, %.0f Hz, SNR %.1f dB, %d pictures, %.2f s of sound\n", prof, v->tv, v->stationName.c_str(), v->callsign.c_str(), v->format.c_str(), v->bandwidthHz, v->snrDb, shown, mono.size() / 48000.0);
    CHECK(v->tv && v->callsign == "LY3TV" && v->stationName == "TV Test", "profile %d: the TV lane and the station's text", prof);
    CHECK(shown >= 50 && badSize == 0, "profile %d: %d pictures, %d of the wrong size (want %zu bytes)", prof, shown, badSize, kaan::tvFrameBytes(kaan::TvShape::Landscape, prof));
    CHECK(std::fabs(v->bandwidthHz - kaan::tvChannelHz(prof)) < 1, "profile %d bandwidth %.0f", prof, v->bandwidthHz);
    const size_t n = 48000;
    CHECK(mono.size() >= 3 * n, "profile %d: sound %.2f s", prof, mono.size() / 48000.0);
    if (mono.size() >= 3 * n) {
        const size_t from = mono.size() - 2 * n;
        const double l1 = level(mono, from, n, 1000), r3 = level(mono, from, n, 3000);
        std::printf("profile %d: 1 kHz %.3f, 3 kHz %.3f\n", prof, l1, r3);   // both sides mixed down in the output: 0.15 and 0.10 sent
        if (prof == 4) CHECK(std::fabs(l1 - 0.15) < 0.04 && r3 < 0.03, "profile %d: 1 kHz %.3f (sent 0.15), 3 kHz %.3f (above the 2.5 kHz sound, must be gone)", prof, l1, r3);
        else CHECK(std::fabs(l1 - 0.15) < 0.04 && std::fabs(r3 - 0.10) < 0.03, "profile %d tones %.3f %.3f", prof, l1, r3);
    }
}

int main(int argc, char** argv) {   // argv[1]: keep the signal there (for kaalm_fake_rtl)
    pictures();
    const double sec = 8.0;
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("kaan_tv_test_" + std::to_string((long)std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(dir);
    const std::string path = (dir / "out.wav").string();
    KaalmTxConfig c;
    c.kind = TxKind::KaanTv;
    c.tvVideo = std::make_shared<Bars>();
    c.slot[0].source = std::make_shared<TwoTones>();
    c.toWav = true;
    c.wavPath = path;
    c.seconds = sec;
    c.slot[0].name = "TV Test";
    c.slot[0].callsign = "LY3TV";
    c.nowPlayingFn = [] { return std::string("Colour Bars"); };
    KaalmTxController tx;
    std::string err;
    CHECK(tx.start(c, err), "start: %s", err.c_str());
    for (int i = 0; i < 3000 && tx.running(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    tx.stop();
    CHECK(std::fabs(tx.occupiedHz() - kaan::kTvChannelHz) < 1, "occupied width %.0f Hz", tx.occupiedHz());
    std::ifstream fi(path, std::ios::binary);
    std::vector<char> bytes((std::istreambuf_iterator<char>(fi)), std::istreambuf_iterator<char>());
    fi.close();
    if (argc > 1) std::filesystem::copy_file(path, argv[1], std::filesystem::copy_options::overwrite_existing);
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    uint16_t ch = 0; uint32_t rate = 0, data = 0;
    if (bytes.size() >= 44) { std::memcpy(&ch, &bytes[22], 2); std::memcpy(&rate, &bytes[24], 4); std::memcpy(&data, &bytes[40], 4); }
    std::printf("WAV: %u channels, %u Hz, %.2f s %s\n", ch, rate, rate ? data / 4.0 / rate : 0.0, tx.lastError().c_str());
    CHECK(ch == 2 && rate == 512000 && bytes.size() >= 44 + (size_t)data, "WAV format");
    if (fails) { std::printf("%d FAILED\n", fails); return 1; }
    std::vector<dect2::cf32> iq(data / 4);
    float pk = 0;
    for (size_t i = 0; i < iq.size(); i++) { int16_t s[2]; std::memcpy(s, &bytes[44 + 4 * i], 4); iq[i] = dect2::cf32(s[0] / 32768.f, s[1] / 32768.f); pk = std::max(pk, std::max(std::fabs(iq[i].real()), std::fabs(iq[i].imag()))); }
    size_t clipped = 0;
    size_t firstClip = 0;
    for (size_t i = 0; i < iq.size(); i++) if (std::fabs(iq[i].real()) > 0.999f || std::fabs(iq[i].imag()) > 0.999f) { if (!clipped) firstClip = i; clipped++; }
    if (clipped) std::printf("first at full scale: %.4f s\n", firstClip / 512000.0);
    std::printf("peak %.2f of full scale, %zu samples at full scale\n", pk, clipped);
    CHECK(clipped * 100000 < iq.size(), "the signal clips (%zu samples)", clipped);
    {   // the library's own receiver on the file
        kaan::TvDemodulator d;
        for (size_t o = 0; o < iq.size(); o += 8192) d.process(reinterpret_cast<const std::complex<float>*>(iq.data() + o), std::min<size_t>(8192, iq.size() - o));
        const kaan::TvStatus s = d.status();
        std::printf("library: locked %d, SNR %.1f dB, groups %llu, lost %llu, offset %.1f Hz\n", s.locked, s.snrDb, (unsigned long long)s.groups, (unsigned long long)s.lostGroups, s.offsetHz);
        CHECK(s.locked && s.groups >= 30, "the library's receiver");
    }

    for (auto& x : iq)   // as an 8-bit radio delivers it
        x = dect2::cf32(std::round(x.real() * 127.5f + 127.5f) / 127.5f - 1.f, std::round(x.imag() * 127.5f + 127.5f) / 127.5f - 1.f);
    AutoReceiver rx;
    rx.setAsync(true);   // as the Listen page runs it
    rx.configure(512000);
    rx.setSilent(true);
    std::vector<int16_t> mono;
    rx.setAudioTap([&](const int16_t* s, size_t n) { mono.insert(mono.end(), s, s + n); });
    const std::shared_ptr<TvFrames> frames = rx.tvFrames();
    std::vector<uint8_t> yuv, last;
    kaan::TvShape shape = kaan::TvShape::Portrait;
    uint64_t seq = 0, seq0 = 0;
    int shown = 0;
    const auto rxT0 = std::chrono::steady_clock::now();
    uint32_t rnd = 12345;
    for (size_t o = 0, step = 0; o < iq.size(); o += step) {   // blocks of any size, as the radio's thread hands them over
        rnd = rnd * 1664525u + 1013904223u;
        step = std::min<size_t>(1 + (rnd >> 8) % 16384, iq.size() - o);
        rx.feed(iq.data() + o, step);
        if (frames->current(yuv, shape, seq, TvFrames::Clock::now() + std::chrono::hours(1))) { shown += (int)(seq - seq0); seq0 = seq; last = yuv; }
    }
    const double rxSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - rxT0).count();
    std::printf("receive: %.2f s for %.2f s of signal\n", rxSec, iq.size() / 512000.0);
    const auto v = rx.viewShared();
    std::printf("view: tv %d, '%s' '%s' '%s', %s, SNR %.1f dB, %d pictures, %.2f s of sound\n", v->tv, v->stationName.c_str(), v->callsign.c_str(), v->nowPlaying.c_str(), v->format.c_str(), v->snrDb, shown, mono.size() / 48000.0);
    CHECK(v->tv && !v->tvPortrait && v->tvColour, "the TV lane plays, landscape, colour");
    CHECK(v->stationName == "TV Test" && v->callsign == "LY3TV" && v->nowPlaying == "Colour Bars", "the station's text");
    CHECK(shown >= 80, "pictures shown %d", shown);
    CHECK(shape == kaan::TvShape::Landscape && last.size() == kaan::tvFrameBytes(shape), "picture size");
    if (!last.empty()) {   // the last picture against the bars as sent; the time of the last picture is not known exactly: the best of the nearby ones
        double best = 0;
        std::vector<uint8_t> want(last.size()), px;
        for (int k = 0; k < 40; k++) {
            bars(sec - 2.0 + k * 0.05, 640, 360, px);
            fitPicture(px.data(), 640, 360, 640 * 4, 0, kaan::tvWidth(shape), kaan::tvHeight(shape), want.data());
            double e = 0;
            for (size_t i = 0; i < last.size(); i++) { const double d = (double)last[i] - want[i]; e += d * d; }
            best = std::max(best, 10 * std::log10(255.0 * 255.0 / (e / (double)last.size() + 1e-9)));
        }
        std::printf("picture: %.1f dB against the bars\n", best);
        CHECK(best > 25, "picture %.1f dB", best);
    }
    const size_t n = 48000;
    CHECK(mono.size() >= 3 * n, "sound %.2f s", mono.size() / 48000.0);
    if (mono.size() >= 3 * n) {
        const size_t from = mono.size() - 2 * n;
        const double l1 = level(mono, from, n, 1000), r3 = level(mono, from, n, 3000);
        std::printf("1 kHz %.3f (sent 0.150 in mono), 3 kHz %.3f (sent 0.100)\n", l1, r3);
        CHECK(std::fabs(l1 - 0.15) < 0.03 && std::fabs(r3 - 0.10) < 0.02, "the tones' levels %.3f %.3f", l1, r3);
    }
    {   // the mode: KAAL-AM only does not take KAAN-TV; KAAN-TV only does; changing the mode while it plays stops it
        auto run = [&](int mode, int switchTo) {
            AutoReceiver m;
            m.setAsync(true);
            m.configure(512000);
            m.setSilent(true);
            m.setMode(mode);
            bool before = false;
            for (size_t o = 0; o < iq.size(); o += 10240) {
                if (switchTo >= 0 && o >= iq.size() * 2 / 3 && m.mode() != switchTo) { before = m.viewShared()->tv; m.setMode(switchTo); }
                m.feed(iq.data() + o, std::min<size_t>(10240, iq.size() - o));
            }
            return std::make_pair(before, m.viewShared()->tv);
        };
        CHECK(!run(2, -1).second, "KAAL-AM only took KAAN-TV");
        CHECK(run(6, -1).second, "KAAN-TV only did not find it");
        const auto sw = run(0, 1);
        CHECK(sw.first && !sw.second, "KAAN-TV played %d, after choosing KAAL-M still %d", sw.first, sw.second);
    }
    for (double rate : {768000.0, 960000.0, 1024000.0, 2048000.0, 2400000.0}) {   // the radio runs faster (For KAAN-TV sets 1.024 MS/s), 7 kHz off tune
        dect2::RationalResampler up;
        std::vector<dect2::cf32> x;
        CHECK(up.configure(512000, rate), "resampler to %.0f", rate);
        up.process(iq.data(), iq.size(), x);
        double ph = 0;
        for (auto& s : x) { s *= dect2::cf32((float)std::cos(ph), (float)std::sin(ph)); ph = std::fmod(ph + 2 * kPi * 7000 / rate, 2 * kPi); }
        AutoReceiver rx2;
        rx2.setAsync(true);
        rx2.configure(rate);
        rx2.setSilent(true);
        const std::shared_ptr<TvFrames> f2 = rx2.tvFrames();
        uint64_t s2 = 0, s20 = 0;
        int n2 = 0;
        std::vector<uint8_t> y2;
        kaan::TvShape sh2;
        const size_t blk = (size_t)(rate * 0.02);
        for (size_t o = 0; o < x.size(); o += blk) {
            rx2.feed(x.data() + o, std::min(blk, x.size() - o));
            if (f2->current(y2, sh2, s2, TvFrames::Clock::now() + std::chrono::hours(1))) { n2 += (int)(s2 - s20); s20 = s2; }
        }
        const auto v2 = rx2.viewShared();
        std::printf("at %.0f Hz: tv %d, SNR %.1f dB, %d pictures\n", rate, v2->tv, v2->snrDb, n2);
        CHECK(v2->tv && n2 >= 60, "KAAN-TV at %.0f Hz: tv %d, %d pictures", rate, v2->tv, n2);
    }
    for (int prof = 1; prof < kaan::kTvProfiles; prof++) profileRun(prof);
    if (fails) { std::printf("%d FAILED\n", fails); return 1; }
    std::printf("OK\n");
    return 0;
}
