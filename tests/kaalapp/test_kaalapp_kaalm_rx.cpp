// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The KAAL-M receive controller of the onair-kaal app (KaalmRx): a synthetic 2x24 broadcast from the generator (two tones, metadata) is fed as baseband
// IQ at 48 kHz and at 250 kHz (the rtl_tcp rate): it locks, reports the profile, decodes the metadata, records audio correlated with the source, and
// selects slot B.
#include "kaalm_rx.h"
#include "dect2/dsp/fftutil.h"
#include "dect2/kaalm/generator.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <unistd.h>
#include <vector>

using namespace dect2;
using namespace dect2::kaalm;
static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); g_fail++; } } while (0)

static std::vector<float> tone(double hz, double sec) {
    std::vector<float> x((size_t)(sec * 48000) * 2);
    for (size_t i = 0; i < x.size() / 2; i++) {
        const double t = (double)i / 48000.0;
        const float v = (float)(0.3 * std::sin(2 * M_PI * hz * t) * (0.7 + 0.3 * std::sin(2 * M_PI * 1.3 * t)));
        x[2 * i] = v; x[2 * i + 1] = v * 0.9f;
    }
    return x;
}

struct Wav { int channels = 0; std::vector<float> left; bool ok = false; };
static Wav readWav(const std::string& path) {
    Wav w;
    std::ifstream f(path, std::ios::binary);
    unsigned char h[44];
    if (!f.read((char*)h, 44) || std::string((char*)h, 4) != "RIFF" || std::string((char*)h + 8, 4) != "WAVE" || std::string((char*)h + 36, 4) != "data") return w;
    w.channels = h[22];
    const uint32_t bytes = h[40] | (h[41] << 8) | (h[42] << 16) | ((uint32_t)h[43] << 24);
    const uint32_t rate = h[24] | (h[25] << 8) | (h[26] << 16) | ((uint32_t)h[27] << 24);
    std::vector<int16_t> d(bytes / 2);
    f.read((char*)d.data(), (std::streamsize)bytes);
    if (rate != 48000 || w.channels < 1 || (size_t)f.gcount() != bytes) return w;
    for (size_t i = 0; i + (size_t)w.channels <= d.size(); i += (size_t)w.channels) w.left.push_back((float)d[i] / 32768.f);
    w.ok = true;
    return w;
}

// best normalised correlation of the recording against the source over a delay window (the codec and the receiver delay the audio): every other sample of six
// seconds, at 12000 delays up to four seconds. The products of all delays come from one transform, the powers from running sums.
static double bestCorr(const std::vector<float>& rec, const std::vector<float>& srcStereo) {
    const size_t skip = 48000 * 2;   // the first two seconds are the lock and the start-up
    const size_t end = std::min(rec.size(), srcStereo.size() / 2), lags = 48000 * 4, span = 48000 * 6, N = 1 << 18;
    if (end <= skip) return 0;
    std::vector<cf32> a(N), b(N);
    std::vector<double> xx(1, 0.0), yy(1, 0.0);   // running sums over every other sample
    for (size_t i = skip, n = 0; n < (lags + span) / 2; i += 2, n++) {
        const double r = i < end ? rec[i] : 0, s = i < end && n < span / 2 ? srcStereo[2 * i] : 0;
        a[n] = cf32((float)r, 0); b[n] = cf32((float)s, 0);
        xx.push_back(xx.back() + r * r); yy.push_back(yy.back() + s * s);
    }
    Fft fft((int)N);
    fft.forward(a.data()); fft.forward(b.data());
    for (size_t i = 0; i < N; i++) a[i] *= std::conj(b[i]);
    fft.inverse(a.data());
    double best = 0;
    for (size_t lag = 0; lag < lags; lag += 4) {
        const size_t from = skip + lag;
        if (from >= end) break;
        const size_t n = (std::min(end, from + span) - from + 1) / 2;
        const double px = xx[lag / 2 + n] - xx[lag / 2], py = yy[n];
        if (px > 0 && py > 0) best = std::max(best, a[lag / 2].real() / (double)N / std::sqrt(px * py));
    }
    return best;
}

static std::vector<cf32> broadcast(Generator& g, double outRate) {
    const std::vector<cf32> bb = g.renderBaseband();   // 48 kHz
    if (outRate == 48000) return bb;
    // linear interpolation up to the rtl rate after zero-order padding is enough for a test: use a windowed-sinc-free cubic-ish linear upsample
    const size_t n = (size_t)((double)bb.size() * outRate / 48000.0);
    std::vector<cf32> y(n);
    for (size_t i = 0; i < n; i++) {
        const double p = (double)i * 48000.0 / outRate;
        const size_t k = (size_t)p;
        const float u = (float)(p - (double)k);
        const cf32 a = bb[std::min(k, bb.size() - 1)], b = bb[std::min(k + 1, bb.size() - 1)];
        y[i] = a * (1 - u) + b * u;
    }
    return y;
}

// The receiver finds the protection level itself: the view describes the signal that is there, not the profile it was opened with.
static void levelView() {
    const ProfileId opened = widthProfileId(1, 3, SignalVariant::Strong);
    for (const ProtectionLevel level : {ProtectionLevel::Weak, ProtectionLevel::Medium}) {
        const BroadcastProfile p = profileWithLevel(opened, level);
        Generator g;
        g.setProfile(opened, level);
        SlotInput in;
        in.name = "Levels"; in.callsign = "LEVEL"; in.pcm = tone(440, 1.36 * 5);
        g.setSlot(0, in);
        const std::vector<cf32> iq = broadcast(g, p.sampleRate);
        kaalapp::KaalmRx rx(opened);
        rx.setSilent(true);
        rx.configure(p.sampleRate);
        const double before = rx.view().bandwidthHz;
        for (size_t o = 0; o < iq.size(); o += 16384) rx.feed(iq.data() + o, std::min<size_t>(16384, iq.size() - o));
        const kaalapp::KaalmRxView v = rx.view();
        printf("level %d: '%s' (%s), %.0f Hz, was %.0f Hz, needs %.1f dB\n", (int)level, v.profileName.c_str(), v.profileText.c_str(), v.bandwidthHz, before, v.needDb);
        CHECK(std::fabs(before - profileById(opened).widthHz()) < 1 && std::fabs(v.bandwidthHz - p.widthHz()) < 1, "level %d: width %.0f, not %.0f", (int)level, v.bandwidthHz, p.widthHz());
        CHECK(v.profileName == p.name && v.needDb > 0, "level %d: name '%s', needs %.1f dB", (int)level, v.profileName.c_str(), v.needDb);
    }
}

int main() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / ("kaalm_rx_test_" + std::to_string(::getpid()));
    fs::create_directories(dir);

    const double sec = 8 * 2.4;
    Generator g;
    g.setProfile(ProfileId::Layered2x24);
    const std::vector<float> tA = tone(440, sec), tB = tone(880, sec);
    SlotInput a; a.pcm = tA; a.channels = 2; a.name = "Alpha FM"; a.callsign = "ALPHA";
    SlotInput b; b.pcm = tB; b.channels = 2; b.name = "Beta Radio"; b.callsign = "BETA";
    g.setSlot(0, a); g.setSlot(1, b);
    StationMetadata md; md.stationName = "Alpha FM"; md.callsign = "ALPHA"; md.nowPlaying = "Test Tone - 440 Hz"; md.bio = "A synthetic test"; md.country = "LT"; md.language = "en";
    g.setMetadata(md);

    for (int pass = 0; pass < 2; pass++) {
        const int slot = pass;
        const double rate = pass == 0 ? 48000.0 : 250000.0;
        const std::vector<cf32> iq = broadcast(g, rate);
        kaalapp::KaalmRx rx(ProfileId::Layered2x24);
        rx.setSilent(true);
        rx.setRecordDir(dir.string());
        rx.configure(rate);
        rx.setPlaySlot(slot);
        rx.setRecording(true);
        for (size_t o = 0; o < iq.size(); o += 16384) rx.feed(iq.data() + o, std::min<size_t>(16384, iq.size() - o));
        const kaalapp::KaalmRxView v = rx.view();   // while the signal is still on
        printf("pass %d (%.0f Hz in, slot %c): locked %d, profile '%s' (%s), snr %.1f dB, layers %d/%d '%s', slots '%s' '%s', md '%s' '%s' '%s', frames %llu lost %llu concealed %llu, cpu %.2f\n",
               pass, rate, 'A' + slot, (int)v.locked, v.profileName.c_str(), v.profileText.c_str(), (double)v.snrDb, v.audioLayersOk, v.audioLayersTotal, v.quality.c_str(),
               v.slotInfo.size() > 0 ? v.slotInfo[0].name.c_str() : "", v.slotInfo.size() > 1 ? v.slotInfo[1].name.c_str() : "", v.stationName.c_str(), v.callsign.c_str(),
               v.nowPlaying.c_str(), (unsigned long long)v.superframes, (unsigned long long)v.lostSuperframes, (unsigned long long)v.groupsConcealed, (double)v.cpu);
        CHECK(v.locked, "pass %d: locked", pass);
        CHECK(v.profileText == "2 x 24 kbit/s, 18.75 kHz wide, 48 kHz rate", "pass %d: profile text '%s'", pass, v.profileText.c_str());
        CHECK(std::fabs(v.bandwidthHz - 18750) < 1, "pass %d: bandwidth %.0f", pass, v.bandwidthHz);
        CHECK(v.slots == 2 && v.selected == slot, "pass %d: slot %d of %d", pass, v.selected, v.slots);
        CHECK(v.slotInfo.size() == 2 && v.slotInfo[0].name == "Alpha FM", "pass %d: slot A name '%s'", pass, v.slotInfo.empty() ? "" : v.slotInfo[0].name.c_str());
        CHECK(v.slotInfo.size() == 2 && v.slotInfo[1].name == "Beta Radio", "pass %d: slot B name", pass);
        if (slot == 0) {
            CHECK(v.stationName == "Alpha FM" && v.callsign == "ALPHA", "metadata name/callsign '%s' '%s'", v.stationName.c_str(), v.callsign.c_str());
            CHECK(v.nowPlaying == md.nowPlaying, "now playing '%s'", v.nowPlaying.c_str());
        }
        CHECK(v.recording && !v.recordPath.empty(), "recording started");
        rx.setRecording(false);
        const std::vector<cf32> pad(4096, cf32(0, 0));
        rx.feed(pad.data(), pad.size());   // closes the file
        CHECK(!rx.view().recording, "recording stopped");
        const Wav w = readWav(v.recordPath);
        CHECK(w.ok && w.channels >= 1, "pass %d: WAV valid (%s)", pass, v.recordPath.c_str());
        if (w.ok) {
            const double c = bestCorr(w.left, slot == 0 ? tA : tB);
            printf("pass %d: recorded %.1f s, %d ch, correlation with the source %.3f\n", pass, (double)w.left.size() / 48000.0, w.channels, c);
            CHECK(c > 0.99, "pass %d: correlation with the source %.3f", pass, c);
            CHECK(w.left.size() > 48000 * 8, "pass %d: recorded %zu samples", pass, w.left.size());
        }
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
    levelView();
    if (g_fail) { printf("kaalapp_kaalm_rx: %d FAILED\n", g_fail); return 1; }
    printf("kaalapp_kaalm_rx: ok\n");
    return 0;
}
