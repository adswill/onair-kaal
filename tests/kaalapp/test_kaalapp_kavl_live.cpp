// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// KAVL sends live: (a) a video file starts sending within 3 s of Start (it is encoded as it goes) and the receiver decodes pictures; (b) the test-pattern
// live source (camera -1: no camera or microphone is opened) goes through KaalmTxController into the receiver and the delay from a picture entering the
// encoder to the screen is measured (the player's own figure from the clock packets; profile 2: the wide profiles have frames of 0.07 s, profile 0 of 0.26 s would not fit 1.5 s). Skips (and passes) when ffmpeg or its AV1 / Opus encoders are not there.
#include "kaalm_tx.h"
#include "kaalm_tx_settings.h"
#include "auto_rx.h"
#include "process.h"
#include "kavl/kavl_phy.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <thread>

using namespace kaalapp;
using Clock = std::chrono::steady_clock;

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL: "); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)

static bool haveEncoders() {
    const std::string ff = findTool("ffmpeg");
    if (ff.empty()) return false;
    FILE* p = processOpen(shellQuote(ff) + " -hide_banner -encoders 2>&1");
    if (!p) return false;
    std::string all;
    char b[512];
    while (std::fgets(b, sizeof(b), p)) all += b;
    processClose(p);
    return all.find("libsvtav1") != std::string::npos && all.find("libopus") != std::string::npos;
}

namespace {
struct Shared {
    std::mutex m;
    std::deque<std::vector<dect2::cf32>> blocks;
    double rate = 0;
    bool first = false;
    Clock::time_point firstAt;
};
class QueueSink : public dect2::TxSink {
public:
    explicit QueueSink(std::shared_ptr<Shared> s) : s_(std::move(s)) {}
    bool open(const dect2::TxTune& t, std::string&) override { std::lock_guard<std::mutex> l(s_->m); s_->rate = t.sampleRate; return true; }
    bool write(const dect2::cf32* x, size_t n, std::string&) override {
        std::lock_guard<std::mutex> l(s_->m);
        if (!s_->first) { s_->first = true; s_->firstAt = Clock::now(); }
        s_->blocks.emplace_back(x, x + n);
        return true;
    }
    void close() override {}
    double sampleRate() const override { return s_->rate; }
    bool realtime() const override { return false; }
private:
    std::shared_ptr<Shared> s_;
};

// runs the controller, feeds the receiver (KAVL mode) with what is sent as it comes, returns the wall time (s from start) each picture appeared
struct Run {
    double firstIq = -1;
    std::vector<double> delay;   // the player's own measure (encoder output to the screen) with each picture
    std::vector<double> picAt;   // picAt[k]: when the (k+1)-th picture was shown
    std::string err;
};

Run run(KaalmTxConfig c, int pictures, double maxSec) {
    Run r;
    auto sh = std::make_shared<Shared>();
    c.sampleRateHz = kavl::kSps * kavl::videoProfile(c.kavlProfile).symRate;   // the sink takes the signal as it is made (no resampling)
    c.sinkFactory = [sh] { return std::unique_ptr<dect2::TxSink>(new QueueSink(sh)); };
    KaalmTxController tx;
    const auto t0 = Clock::now();
    std::string err;
    if (!tx.start(c, err)) { r.err = err; return r; }
    AutoReceiver rx;
    bool configured = false;
    int rev = 0;
    while (std::chrono::duration<double>(Clock::now() - t0).count() < maxSec && rev < pictures) {
        std::vector<dect2::cf32> blk;
        {
            std::lock_guard<std::mutex> l(sh->m);
            if (sh->first && r.firstIq < 0) r.firstIq = std::chrono::duration<double>(sh->firstAt - t0).count();
            if (!sh->blocks.empty()) { blk = std::move(sh->blocks.front()); sh->blocks.pop_front(); }
        }
        if (!blk.empty()) {
            if (!configured) { rx.configure(sh->rate); rx.setSilent(true); rx.setMode(14); configured = true; }
            rx.feed(blk.data(), blk.size());
            rx.flush();
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        if (configured) {
            const auto v = rx.viewShared();
            const int now = v ? v->kavl.pictureRev : 0;
            for (; rev < now; rev++) r.delay.push_back(v->kavl.delaySec), r.picAt.push_back(std::chrono::duration<double>(Clock::now() - t0).count());
        }
    }
    tx.stop();
    return r;
}
}  // namespace

static const int kLiveProfile = 2;

int main() {
    if (!haveEncoders()) { std::printf("SKIP: no ffmpeg with libsvtav1 and libopus\n"); return 0; }
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("kaal_kavl_live_" + std::to_string((long)Clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(dir);
    const std::string clip = (dir / "clip.mkv").string();
    const std::string mk = shellQuote(findTool("ffmpeg")) + " -hide_banner -loglevel error -y -f lavfi -i testsrc=duration=20:size=320x240:rate=15 -f lavfi -i sine=frequency=440:duration=20 -c:v ffv1 -c:a pcm_s16le " + shellQuote(clip);
    if (processRun(mk) != 0) { std::printf("FAIL: could not make the test clip\n"); return 1; }
    {   // (a) a file
        KaalmTxConfig c;
        c.kind = TxKind::Kavl;
        c.kavlProfile = 0;
        c.kavlFile = clip;
        c.kavlLoop = false;
        c.slot[0].name = "Test";
        c.slot[0].callsign = "TEST";
        const Run r = run(c, 3, 30);
        std::printf("file: first IQ after %.2f s, pictures %zu%s\n", r.firstIq, r.picAt.size(), r.err.c_str());
        CHECK(r.err.empty(), "start: %s", r.err.c_str());
        CHECK(r.firstIq >= 0 && r.firstIq < 3.0, "the first IQ comes within 3 s of Start (%.2f s)", r.firstIq);
        CHECK(r.picAt.size() >= 3, "pictures decoded from a file sent as it is encoded (%zu)", r.picAt.size());
    }
    {   // (b) the test-pattern live source
        KaalmTxConfig c;
        c.kind = TxKind::Kavl;
        c.kavlProfile = kLiveProfile;
        c.kavlSource = 1;
        c.kavlCamera = -1;   // a test pattern: no camera is opened
        c.kavlMic = -1;
        c.slot[0].name = "Test";
        c.slot[0].callsign = "TEST";
        const int fps = kavl::videoProfile(kLiveProfile).fps, want = fps * 12;
        const Run r = run(c, want, 60);
        std::printf("live: first IQ after %.2f s, pictures %zu\n", r.firstIq, r.picAt.size());
        CHECK(r.err.empty(), "start: %s", r.err.c_str());
        CHECK((int)r.picAt.size() >= want, "live pictures decoded (%zu of %d)", r.picAt.size(), want);
        if ((int)r.picAt.size() >= want) {
            // the player measures the delay itself: the transmitter's clock packets give the wall time at which each picture left the encoder, the
            // picture is shown at the end of the receiver's play-out buffer. Tune-in may wait for a key frame, so only the last pictures count.
            const double d = r.delay.back();
            std::printf("live delay (encoder output to the picture shown): %.2f s\n", d);
            CHECK(d >= 0 && d < 1.5, "the live delay is under 1.5 s (%.2f s)", d);
        }
    }
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    if (fails) { std::printf("%d FAILED\n", fails); return 1; }
    std::printf("OK\n");
    return 0;
}
