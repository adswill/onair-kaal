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
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <thread>

using namespace kaalapp;
using Clock = std::chrono::steady_clock;

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL: "); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)

// The delay figures are those of SVT-AV1's real-time mode. An older SVT-AV1 (1.7 in Ubuntu 24.04) does not know it: the programme still goes out, later.
static bool haveRealTimeMode() {
    FILE* p = processOpen(shellQuote(findTool("ffmpeg")) + " -hide_banner -loglevel warning -f lavfi -i testsrc=duration=0.2:size=320x240:rate=15 -pix_fmt yuv420p -c:v libsvtav1 -preset 10 -svtav1-params rtc=1 -f null - 2>&1");
    if (!p) return false;
    std::string all;
    char b[512];
    while (std::fgets(b, sizeof(b), p)) all += b;
    return processClose(p) == 0 && all.find("Error parsing option rtc") == std::string::npos;
}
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
    std::vector<std::pair<double, double>> trace;   // (seconds from Start, the player's delay figure) at every poll with a known delay
    double maxQueueSec = 0;        // the most signal the test's receiver had waiting (a receiver slower than the signal would show as delay)
    double soundLagMs = 0;
    double soundMs = 0, soundGapMs = 0;   // KAVA sound put out, the silence in it
    long shown = 0, skipped = 0;   // pictures put on the screen / skipped for being late (the player's own count)
    std::string err;
};

Run run(KaalmTxConfig c, int pictures, double maxSec) {   // stops after that many pictures or maxSec; pictures < 0: runs the whole maxSec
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
    while (std::chrono::duration<double>(Clock::now() - t0).count() < maxSec && (pictures < 0 || rev < pictures)) {
        std::vector<dect2::cf32> blk;
        {
            std::lock_guard<std::mutex> l(sh->m);
            if (sh->first && r.firstIq < 0) r.firstIq = std::chrono::duration<double>(sh->firstAt - t0).count();
            if (!sh->blocks.empty()) {
                size_t q = 0;
                for (const auto& b : sh->blocks) q += b.size();
                r.maxQueueSec = std::max(r.maxQueueSec, q / std::max(1.0, sh->rate));
                blk = std::move(sh->blocks.front());
                sh->blocks.pop_front();
            }
        }
        if (!blk.empty()) {
            if (!configured) { rx.configure(sh->rate); rx.setSilent(true); rx.setMode(14); configured = true; }
            rx.feed(blk.data(), blk.size());   // (no flush: waiting for the receiver here would hold the picture clock of this loop back)
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        if (configured) {
            const auto v = rx.viewShared();
            const int now = v ? v->kavl.pictureRev : 0;
            if (v) {
                r.shown = v->kavl.shown;
                r.skipped = v->kavl.skipped;
                r.soundMs = v->kavl.soundMs;
                r.soundLagMs = v->kavl.soundLagMs;
                r.soundGapMs = v->kavl.soundGapMs;
                if (v->kavl.delaySec >= 0) r.trace.emplace_back(std::chrono::duration<double>(Clock::now() - t0).count(), v->kavl.delaySec);
            }
            for (; rev < now; rev++) r.delay.push_back(v->kavl.delaySec), r.picAt.push_back(std::chrono::duration<double>(Clock::now() - t0).count());
        }
    }
    tx.stop();
    return r;
}
}  // namespace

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
    if (!haveRealTimeMode()) std::printf("SKIP the live delays: this ffmpeg's SVT-AV1 has no real-time mode\n");
    else {   // (b) the test-pattern live source, 20 s on profiles 0, 1, 2 and the app's default (one after the other: each encodes in real time, and four at once would load the machine and distort the figures)
        const int profiles[4] = {0, 1, 2, KaalmTxConfig().kavlProfile};
        Run res[4];
        const char* only = std::getenv("KAVL_LIVE_ONLY");   // a profile index of the table: one run only (for tuning)
        for (int i = 0; i < 4; i++) {
            if (only && std::atoi(only) != i) continue;
            KaalmTxConfig c;
            c.kind = TxKind::Kavl;
            c.kavlProfile = profiles[i];
            c.kavlSource = 1;
            c.kavlCamera = -1;   // a test pattern: no camera is opened
            c.kavlMic = -1;
            c.slot[0].name = "Test";
            c.slot[0].callsign = "TEST";
            res[i] = run(c, -1, 20);
        }
        // the player measures the delay itself: the transmitter's clock packets give the wall time at which each picture left the encoder, the picture is
        // shown at the end of the receiver's play-out buffer. The figure is smoothed (0.9 / 0.1) inside the player.
        auto around = [](const Run& r, double a, double b) {   // mean delay of the polls from a to b s
            double s = 0;
            int n = 0;
            for (const auto& p : r.trace) if (p.first >= a && p.first <= b) s += p.second, n++;
            return n ? s / n : -1.0;
        };
        if (std::getenv("KAVL_LIVE_TRACE")) for (const auto& p : res[3].trace) { static double lastT = -1; if (p.first - lastT >= 1.0) { std::printf("  t=%.1f delay %.2f\n", p.first, p.second); lastT = p.first; } }
        std::printf("live profile      frame s  first pic s  delay 5 s*  delay 20 s  climb  limit  shown  skipped  rx queue s\n");
        for (int i = 0; i < 4; i++) {
            if (only && std::atoi(only) != i) continue;
            const Run& r = res[i];
            const double frame = kavl::frameSeconds(kavl::videoProfile(profiles[i]));
            // Profile 7 (KAVA sound, i == 3): the picture waits for its sound, which is ready 2.8 s after its first sample (two 0.898 s packets), so its delay is the
            // sound path's: measured 5.7 s (3.0 s picture path + 2.8 s), limit 5.7 + 0.5 = 6.2 s. The other profiles keep 3 frames + 0.3 s, at least 1.5 s.
            const double limit = i == 3 ? 6.2 : std::max(1.5, 3 * frame + 0.3);
            const double first = r.picAt.empty() ? -1 : r.picAt.front();
            // (profile 7: the first pictures come once the sound is ready, so the delay at "5 s" is read at 12 s, after the picture has started)
            const double d5 = i == 3 ? around(r, 12.0, 13.0) : around(r, 4.5, 5.5), d20 = around(r, 18.5, 20.0);
            const double pct = r.shown + r.skipped > 0 ? 100.0 * r.skipped / (r.shown + r.skipped) : 100.0;
            std::printf("live %-24s %5.3f %9.2f %10.2f %10.2f %7.2f %6.2f %6ld %5ld (%.1f %%) %5.2f\n", kavl::videoProfile(profiles[i]).name, frame, first, d5, d20, d20 - d5, limit, r.shown, r.skipped, pct, r.maxQueueSec);
            const char* nm = kavl::videoProfile(profiles[i]).name;
            CHECK(r.err.empty(), "%s: start: %s", nm, r.err.c_str());
            // A long air frame cannot make it: the receiver needs two air frames to find the frame start, decodes the third, and the key frame is in it or in
            // the next (first IQ 0.4 s + 4 x 0.898 s = 4.0 s, measured 3.6 to 4.5 s); the limit follows the air time: 4 x air + 1.2 s (4.8 s), never under 2.5 s
            const double firstLimit = std::max(2.5, 4 * frame + 1.2);
            CHECK(first >= 0 && first < firstLimit, "%s: the first picture within %.2f s (%.2f s)", nm, firstLimit, first);
            CHECK(d5 >= 0 && d20 >= 0, "%s: a delay figure at 5 s and at 20 s (%.2f, %.2f)", nm, d5, d20);
            CHECK(d20 < limit, "%s: the live delay at 20 s is under %.2f s (%.2f s)", nm, limit, d20);
            CHECK(d20 - d5 <= 0.3, "%s: the delay did not climb more than 0.3 s from 5 s (12 s on profile 7) to 20 s (%.2f -> %.2f)", nm, d5, d20);
            if (r.soundMs > 0 || i == 3) {   // sound (KAVA on the app default): gap-free
                const double gp = r.soundMs > 0 ? 100.0 * r.soundGapMs / (r.soundMs + r.soundGapMs) : 100.0;
                std::printf("     sound %.1f s, silence %.0f ms (%.2f %%), plays %.2f s behind the picture\n", r.soundMs / 1000.0, r.soundGapMs, gp, r.soundLagMs / 1000.0);
                CHECK(r.soundMs > 0, "%s: sound was played", nm);
                CHECK(r.soundMs <= 0 || std::fabs(r.soundLagMs) <= 80.0, "%s: sound within 80 ms of the picture (%.0f ms behind it)", nm, r.soundLagMs);
                CHECK(gp < 1.0, "%s: sound underruns under 1 %% (%.2f %%)", nm, gp);
            }
            CHECK(pct < 2.0, "%s: late pictures under 2 %% (%.1f %%)", nm, pct);
        }
    }
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    if (fails) { std::printf("%d FAILED\n", fails); return 1; }
    std::printf("OK\n");
    return 0;
}
