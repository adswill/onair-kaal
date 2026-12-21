// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// KA Link 1.0 section 9, the frames: rule 5 on a real KAAN transmit channel (the counter counts what the app sent, never more than OnAir granted, the credit
// sum is capped at 4 s, an "underrun" message is accepted), and rule 8, the binary layouts (cs16, cs8, cf32 and the audio, video, image and data frames),
// read byte by byte off a socket so a change of the encoder shows.
#include "kaal_link.h"
#include "kaalm_tx.h"
#include "kalink/kalink.h"
#include "kalink_raw.h"
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)
using namespace kaalapp;
using kalinkraw::Frame;
using kalinkraw::Raw;
using Clock = std::chrono::steady_clock;
using cf = kalink::cf;

static uint64_t u64(const std::string& s, size_t o) { uint64_t v; std::memcpy(&v, s.data() + o, 8); return v; }
static uint32_t u32(const std::string& s, size_t o) { uint32_t v; std::memcpy(&v, s.data() + o, 4); return v; }
static uint16_t u16(const std::string& s, size_t o) { uint16_t v; std::memcpy(&v, s.data() + o, 2); return v; }
static float f32(const std::string& s, size_t o) { float v; std::memcpy(&v, s.data() + o, 4); return v; }
static double f64(const std::string& s, size_t o) { double v; std::memcpy(&v, s.data() + o, 8); return v; }

// ---- rule 5: the app's own KAAN transmitter on a transmit channel
class Tone : public IAudioSource {
public:
    size_t read(float* x, size_t n) override { for (size_t i = 0; i < n; i++, n_++) { x[2 * i] = x[2 * i + 1] = (float)(0.3 * std::sin(2 * 3.14159265358979 * 700 * (double)n_ / 48000)); } return n; }
    int sampleRate() const override { return 48000; }
    int channels() const override { return 2; }
private:
    uint64_t n_ = 0;
};
class LinkSink : public dect2::TxSink {   // as the app's: the transmitter writes ahead (2 s), the link takes what OnAir has credit for
public:
    explicit LinkSink(double rate) : rate_(rate) {}
    bool open(const dect2::TxTune&, std::string&) override { return true; }
    bool write(const dect2::cf32* x, size_t n, std::string&) override {
        std::unique_lock<std::mutex> l(mu_);
        cv_.wait(l, [&] { return closed_ || q_.size() < (size_t)(rate_ * 2); });
        if (closed_) return false;
        q_.insert(q_.end(), x, x + n);
        return true;
    }
    void close() override { { std::lock_guard<std::mutex> l(mu_); closed_ = true; } cv_.notify_all(); }
    double sampleRate() const override { return rate_; }
    bool realtime() const override { return false; }
    bool basebandOnly() const override { return true; }
    bool anyRate() const override { return true; }
private:
    double rate_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<dect2::cf32> q_;
    bool closed_ = false;
};

struct Counted {   // what arrived on one channel
    uint64_t samples = 0;
    uint64_t frames = 0;
    bool contiguous = true;   // every frame's counter is the sum of the samples before it
    size_t badSize = 0;       // frames whose size is not 16 + n * 4 (cs16)
};
// reads IQ frames of channel ch for ms (stops early at stopAt samples and then waits quietAfter ms more to see whether more come)
static void drain(Raw& r, uint32_t ch, Counted& c, int ms) {
    auto t0 = Clock::now();
    Frame f;
    while (std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count() < ms) {
        if (!r.frame(f, 100) || f.kind != 1 || f.ch != ch) continue;
        if (f.payload.size() < 16 || (f.payload.size() - 16) % 4) { c.badSize++; continue; }
        const uint64_t n = (f.payload.size() - 16) / 4;
        if (u64(f.payload, 0) != c.samples) c.contiguous = false;
        c.samples += n; c.frames++;
    }
}

static void rule5(const std::string& dir) {
    KaalmTxController tx;
    LinkTxStarter start = [&](TxKind k, double rate, std::function<std::unique_ptr<dect2::TxSink>()> sink, std::string& err) {
        KaalmTxConfig c;
        c.kind = k;
        c.slot[0].source = std::make_shared<Tone>();
        c.slot[0].name = "KASI";
        c.meta.stationName = "KASI";
        c.slotB = false;
        c.sampleRateHz = rate;
        c.sinkFactory = sink;
        return tx.start(c, err);
    };
    std::string err;
    auto link = startKaLink(start, [&] { tx.stop(); }, dir, err);
    CHECK(link != nullptr, "start: %s", err.c_str());
    if (!link) return;
    const auto apps = kalink::Client::discover(dir);
    CHECK(apps.size() == 1, "manifests %zu", apps.size());
    if (apps.empty()) { stopKaLink(link); return; }
    const double rate = linkKindRateHz(TxKind::Kaan);
    const uint64_t second = (uint64_t)rate;
    Raw r; CHECK(r.open(kaLinkPort(*link)), "connect");
    r.json("{\"type\":\"hello\",\"protocol\":[1,0],\"client\":\"t\",\"token\":\"" + apps[0].token + "\",\"caps\":[\"rx\",\"tx\"]}");
    CHECK(r.until("\"welcome\"", 2000), "no welcome");
    r.json("{\"type\":\"open\",\"channel\":1,\"mode\":\"kaan\",\"dir\":\"tx\",\"rate\":" + std::to_string((long)rate) + ",\"format\":\"cs16\"}", 1);
    CHECK(r.until("\"opened\"", 3000), "tx channel not opened");
    r.json("{\"type\":\"start\",\"channel\":1}", 1);
    Counted c;
    // no credit, no IQ: the app never sends more than OnAir granted
    drain(r, 1, c, 700);
    CHECK(c.samples == 0, "%llu samples came without credit", (unsigned long long)c.samples);
    // a credit of 0.25 s: exactly that much comes, in frames whose counter is continuous from 0
    const uint64_t quarter = second / 4;
    r.json("{\"type\":\"credit\",\"channel\":1,\"samples\":" + std::to_string(quarter) + "}", 1);
    for (int i = 0; i < 100 && c.samples < quarter; i++) drain(r, 1, c, 100);
    drain(r, 1, c, 500);   // and nothing beyond it
    CHECK(c.samples == quarter, "credit %llu, sent %llu", (unsigned long long)quarter, (unsigned long long)c.samples);
    CHECK(c.contiguous && c.badSize == 0, "counter not continuous or a frame of the wrong size (%zu)", c.badSize);
    // an underrun message (zeros OnAir inserted) is taken without a fuss: the link stays, and the app's counter goes on from what the app sent
    r.json("{\"type\":\"underrun\",\"channel\":1,\"samples\":12345}", 1);
    r.json("{\"type\":\"ping\",\"t\":7}");
    CHECK(r.until("\"pong\"", 2000), "the link did not answer after an underrun message");
    const uint64_t before = c.samples;
    // credit is additive and capped at 4 s: ten seconds at once gives four
    r.json("{\"type\":\"credit\",\"channel\":1,\"samples\":" + std::to_string(second * 10) + "}", 1);
    for (int i = 0; i < 150 && c.samples < before + 4 * second; i++) drain(r, 1, c, 100);
    drain(r, 1, c, 1000);
    CHECK(c.samples == before + 4 * second, "ten seconds of credit, capped at 4 s: sent %llu of %llu", (unsigned long long)(c.samples - before), (unsigned long long)(4 * second));
    CHECK(c.contiguous && c.badSize == 0, "counter not continuous after the underrun message and the big credit");
    r.json("{\"type\":\"close\",\"channel\":1}", 1);
    r.json("{\"type\":\"ping\",\"t\":8}");
    CHECK(r.until("\"pong\"", 2000), "no pong after close");
    tx.stop();
    stopKaLink(link);
}

// ---- rule 8: layouts, from an in-process server whose handlers send one of each
static kalink::Json mode(const std::string& id) {
    kalink::Json j;
    kalink::Json::parse("{\"id\":\"" + id + "\",\"name\":\"Frames\",\"rx\":true,\"tx\":true,\"rate\":48000,\"width\":40000}", j);
    return j;
}
static cf signalAt(uint64_t i) { return cf(0.9f * (float)std::sin(0.05 * (double)i), 0.25f * (float)std::cos(0.031 * (double)i)); }
static bool open(Raw& r, const std::string& tok, int ch, const char* dir, const char* fmt) {
    r.json("{\"type\":\"open\",\"channel\":" + std::to_string(ch) + ",\"mode\":\"frames\",\"dir\":\"" + dir + "\",\"rate\":48000,\"format\":\"" + fmt + "\"}", (uint32_t)ch);
    return r.until("\"opened\"", 3000);
}
static bool first(Raw& r, int kind, uint32_t ch, Frame& f, int ms = 3000) {
    auto t0 = Clock::now();
    while (std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count() < ms) if (r.frame(f, 100) && f.kind == kind && f.ch == ch) return true;
    return false;
}

static void rule8(const std::string& dir) {
    kalink::ServerConfig cfg;
    cfg.app_id = "frames"; cfg.name = "Frames"; cfg.version = "1"; cfg.manifest_dir = dir;
    kalink::Server srv(cfg);
    std::atomic<uint64_t> rxN{0};
    std::atomic<double> rxSum{0};
    std::mutex mu;
    std::vector<cf> keep;   // what on_iq saw first
    kalink::ModeHandler h;
    h.on_iq = [&](kalink::Channel& ch, const cf* iq, size_t n, uint64_t) {
        double s = 0;
        for (size_t i = 0; i < n; i++) s += std::norm(iq[i]);
        { std::lock_guard<std::mutex> l(mu); if (keep.empty()) keep.assign(iq, iq + std::min<size_t>(n, 8)); }
        rxSum = rxSum + s; rxN += n;
        if (rxN == n) {   // the first IQ of the channel: one frame of every kind goes back
            const float pcm[6] = {0.5f, -0.25f, 1.0f, -1.0f, 0.125f, 0.0f};   // 3 frames, 2 channels
            ch.send_audio(pcm, 3, 44100, 2);
            const uint8_t vid[5] = {9, 8, 7, 6, 5};
            ch.send_video(2, 0x0102, 0x0304, 0x1112131415161718ull, vid, sizeof vid);
            const uint8_t img[4] = {0x89, 'P', 'N', 'G'};
            ch.send_image(1, 0x01020304u, img, sizeof img);
            const uint8_t dat[3] = {'a', 'b', 'c'};
            ch.send_data(true, "note.txt", dat, sizeof dat);
        }
    };
    h.pull = [&](kalink::Channel& ch, cf* out, size_t n) { const uint64_t base = ch.samples_sent(); for (size_t i = 0; i < n; i++) out[i] = signalAt(base + i); return n; };
    srv.add_mode(mode("frames"), h);
    std::string err;
    CHECK(srv.start(&err), "server: %s", err.c_str());
    if (srv.port() <= 0) return;
    auto connect = [&](Raw& r) {
        r.open(srv.port());
        r.json("{\"type\":\"hello\",\"protocol\":[1,0],\"client\":\"t\",\"token\":\"" + srv.token() + "\",\"caps\":[\"rx\",\"tx\"]}");
        return r.until("\"welcome\"", 2000);
    };
    const int N = 4800;
    // transmit: the same signal in the three formats; the frame sizes, the exact scale, and the same RMS
    const char* fmts[3] = {"cs16", "cs8", "cf32"};
    const size_t bps[3] = {4, 2, 8};
    double rms[3] = {0, 0, 0};
    for (int k = 0; k < 3; k++) {
        Raw r; CHECK(connect(r), "welcome %s", fmts[k]);
        CHECK(open(r, srv.token(), 1, "tx", fmts[k]), "open tx %s", fmts[k]);
        r.json("{\"type\":\"credit\",\"channel\":1,\"samples\":" + std::to_string(N) + "}", 1);
        r.json("{\"type\":\"start\",\"channel\":1}", 1);
        uint64_t got = 0; double sum = 0; size_t sizeBad = 0; bool exact = true;
        Frame f;
        for (int tries = 0; got < (uint64_t)N && tries < 100; tries++) {
            if (!first(r, 1, 1, f, 1000)) break;
            if (f.payload.size() < 16 || (f.payload.size() - 16) % bps[k]) { sizeBad++; continue; }
            CHECK(u64(f.payload, 0) == got, "%s counter %llu, expected %llu", fmts[k], (unsigned long long)u64(f.payload, 0), (unsigned long long)got);
            CHECK(f64(f.payload, 8) == 0.0, "%s centre %f", fmts[k], f64(f.payload, 8));
            const size_t n = (f.payload.size() - 16) / bps[k];
            for (size_t i = 0; i < n; i++) {
                const size_t o = 16 + i * bps[k];
                double a, b;
                if (k == 0) { int16_t x, y; std::memcpy(&x, &f.payload[o], 2); std::memcpy(&y, &f.payload[o + 2], 2); a = x / 32768.0; b = y / 32768.0; }
                else if (k == 1) { a = (int8_t)f.payload[o] / 128.0; b = (int8_t)f.payload[o + 1] / 128.0; }
                else { a = f32(f.payload, o); b = f32(f.payload, o + 4); }
                const cf want = signalAt(got + i);
                const double tol = k == 0 ? 0.51 / 32768 : k == 1 ? 0.51 / 128 : 1e-6;   // rounded to the nearest step
                if (std::fabs(a - want.real()) > tol || std::fabs(b - want.imag()) > tol) exact = false;
                sum += a * a + b * b;
            }
            got += n;
        }
        CHECK(got == (uint64_t)N, "%s: %llu samples of %d", fmts[k], (unsigned long long)got, N);
        CHECK(sizeBad == 0, "%s: %zu frames of a size that is not 16 + n * %zu", fmts[k], sizeBad, bps[k]);
        CHECK(exact, "%s: a sample is off by more than one step of the format (the scale is %s)", fmts[k], k == 0 ? "1/32768" : k == 1 ? "1/128" : "1");
        rms[k] = got ? std::sqrt(sum / (double)got) : 0;
    }
    CHECK(rms[2] > 0.5 && rms[2] < 0.8, "cf32 rms %.4f", rms[2]);
    CHECK(std::fabs(rms[0] - rms[2]) < 0.001 && std::fabs(rms[1] - rms[2]) < 0.01, "rms differs across formats: cs16 %.5f cs8 %.5f cf32 %.5f", rms[0], rms[1], rms[2]);
    // receive: one pulse of constant value in each format; the server reads the same number back; and one frame of each kind comes back after the first IQ
    double rxRms[3] = {0, 0, 0};
    for (int k = 0; k < 3; k++) {
        Raw r; CHECK(connect(r), "welcome rx %s", fmts[k]);
        const int ch = 2 + k;
        CHECK(open(r, srv.token(), ch, "rx", fmts[k]), "open rx %s", fmts[k]);
        rxSum = 0; rxN = 0;
        { std::lock_guard<std::mutex> l(mu); keep.clear(); }
        std::string pay(16, 0);
        const double centre = 433.92e6;
        std::memcpy(&pay[8], &centre, 8);   // the counter is 0
        const int n = 1000;
        for (int i = 0; i < n; i++) {
            const cf v = signalAt((uint64_t)i);
            if (k == 0) { int16_t a = (int16_t)std::lround(v.real() * 32768), b = (int16_t)std::lround(v.imag() * 32768); pay.append((const char*)&a, 2); pay.append((const char*)&b, 2); }
            else if (k == 1) { int8_t a = (int8_t)std::lround(v.real() * 128), b = (int8_t)std::lround(v.imag() * 128); pay.append((const char*)&a, 1); pay.append((const char*)&b, 1); }
            else { float a = v.real(), b = v.imag(); pay.append((const char*)&a, 4); pay.append((const char*)&b, 4); }
        }
        CHECK(pay.size() == 16 + (size_t)n * bps[k], "%s frame size %zu", fmts[k], pay.size());
        r.send(1, (uint32_t)ch, pay);
        for (int i = 0; i < 100 && rxN < (uint64_t)n; i++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        CHECK(rxN == (uint64_t)n, "%s: the server read %llu samples of %d", fmts[k], (unsigned long long)rxN.load(), n);
        rxRms[k] = rxN ? std::sqrt(rxSum / (double)rxN) : 0;
        { std::lock_guard<std::mutex> l(mu); CHECK(keep.size() == 8 && std::fabs(keep[1].real() - signalAt(1).real()) < 0.01f && std::fabs(keep[1].imag() - signalAt(1).imag()) < 0.01f, "%s: the second sample read back wrong", fmts[k]); }
        if (k == 0) {   // the frames the handler sent back, once each, layouts as in section 9
            Frame f;
            CHECK(first(r, 2, (uint32_t)ch, f), "no audio frame");
            CHECK(f.payload.size() == 4 + 1 + 6 * 4 && u32(f.payload, 0) == 44100 && (uint8_t)f.payload[4] == 2, "audio header: size %zu rate %u channels %d", f.payload.size(), f.payload.size() >= 4 ? u32(f.payload, 0) : 0, f.payload.size() >= 5 ? (int)(uint8_t)f.payload[4] : -1);
            const float want[6] = {0.5f, -0.25f, 1.0f, -1.0f, 0.125f, 0.0f};
            bool pcmOk = f.payload.size() == 29;
            for (int i = 0; pcmOk && i < 6; i++) pcmOk = f32(f.payload, 5 + 4 * i) == want[i];
            CHECK(pcmOk, "audio samples are not float32 little endian, interleaved");
            CHECK(first(r, 3, (uint32_t)ch, f), "no video frame");
            CHECK(f.payload.size() == 1 + 2 + 2 + 8 + 5 && (uint8_t)f.payload[0] == 2 && u16(f.payload, 1) == 0x0102 && u16(f.payload, 3) == 0x0304 && u64(f.payload, 5) == 0x1112131415161718ull && (uint8_t)f.payload[13] == 9 && (uint8_t)f.payload[17] == 5,
                  "video layout (codec u8, w u16, h u16, pts u64, data): size %zu", f.payload.size());
            CHECK(first(r, 4, (uint32_t)ch, f), "no image frame");
            CHECK(f.payload.size() == 1 + 4 + 4 && (uint8_t)f.payload[0] == 1 && u32(f.payload, 1) == 0x01020304u && (uint8_t)f.payload[5] == 0x89 && f.payload[6] == 'P',
                  "image layout (format u8, id u32, file): size %zu", f.payload.size());
            CHECK(first(r, 5, (uint32_t)ch, f), "no data frame");
            CHECK(f.payload.size() == 1 + 2 + 8 + 3 && (uint8_t)f.payload[0] == 1 && u16(f.payload, 1) == 8 && f.payload.compare(3, 8, "note.txt") == 0 && f.payload.compare(11, 3, "abc") == 0,
                  "data layout (kind u8, name length u16, name, bytes): size %zu", f.payload.size());
        }
    }
    CHECK(std::fabs(rxRms[0] - rxRms[2]) < 0.001 && std::fabs(rxRms[1] - rxRms[2]) < 0.01, "receive rms differs across formats: cs16 %.5f cs8 %.5f cf32 %.5f", rxRms[0], rxRms[1], rxRms[2]);
    srv.stop();
}

int main() {
    namespace fs = std::filesystem;
    const std::string base = (fs::temp_directory_path() / ("kalink_frames_" + std::to_string((long)Clock::now().time_since_epoch().count()))).string();
    rule5(base + "_a");
    rule8(base + "_b");
    std::error_code ec; fs::remove_all(base + "_a", ec); fs::remove_all(base + "_b", ec);
    if (fails) { std::printf("%d FAILED\n", fails); return 1; }
    std::printf("ok\n");
    return 0;
}
