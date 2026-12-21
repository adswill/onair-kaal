// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
#include "kavl_lane.h"
#include "kavl_rx.h"
#include "dect2/audio/audioout.h"
#include "kavl/kavl_phy.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

namespace kaalapp {

constexpr double kHoldSec = 5.0;          // "on" this long after the last picture
constexpr size_t kMaxQueuedSec = 2;       // the decoder fell this many seconds behind: drop what is waiting

struct KavlLane::Impl {
    mutable std::mutex mu;                // everything below
    KavlView v;
    std::chrono::steady_clock::time_point lastPic{};
    float volume = 1; bool muted = false, silent = false;

    std::mutex qm;
    std::condition_variable cv, idle;
    std::deque<std::vector<std::complex<float>>> q;
    size_t queued = 0;
    double rate = 0;
    bool busy = false, quit = false, reset = false;
    std::thread th;

    std::unique_ptr<KavlRx> rx;           // worker thread only
    std::unique_ptr<dect2::AudioOut> out;

    void start() { th = std::thread([this] { loop(); }); }
    void stopThread() {
        { std::lock_guard<std::mutex> l(qm); quit = true; }
        cv.notify_all();
        if (th.joinable()) th.join();
        quit = false;
    }
    void playAudio() {
        if (!rx) return;
        float vol; bool mt, si;
        { std::lock_guard<std::mutex> g(mu); vol = volume; mt = muted; si = silent; }
        float buf[2 * 960];
        for (int i = 0; i < 20; i++) {
            const size_t got = rx->readAudio(buf, 960);
            if (!got) break;
            if (si) continue;   // silent: the sound is read (so it does not pile up) but not played
            if (!out) { out = std::make_unique<dect2::AudioOut>(); if (!out->start(48000)) { out.reset(); return; } out->setStartThreshold(9600); }
            out->setVolume(vol); out->setMuted(mt);
            if (out->bufferedFrames() > 48000 * 2) out->flush();
            out->write(buf, (int)got);
        }
    }
    void pictures() {
        KavlRx::Picture p;
        bool got = false;
        while (rx->latestPicture(p)) got = true;
        std::lock_guard<std::mutex> g(mu);
        if (got) { v.w = p.w; v.h = p.h; v.nv12 = std::make_shared<const std::vector<uint8_t>>(std::move(p.nv12)); v.pictureRev++; lastPic = std::chrono::steady_clock::now(); }
        v.lost = rx->lost(); v.frames = rx->frames();
        const auto st = rx->stats();
        v.snrDb = st.esn0;
        v.delaySec = rx->delaySec();
        v.soundMs = rx->soundMs(); v.soundGapMs = rx->soundGapMs(); v.soundLagMs = rx->soundLagMs();
        v.shown = rx->shown(); v.skipped = rx->skipped();
        if (st.profile >= 0) { v.profile = kavl::videoProfile(st.profile).name; v.sound = kavl::soundName(kavl::videoProfile(st.profile)); }
        if (!st.callsign.empty()) v.callsign = st.callsign;
        RxEngine::StationView sv;
        if (rx->station(sv) && !sv.info.name.empty()) v.station = sv.info.name;
    }
    // Playing (a picture lately, or a buffered one still to come): the sound is pulled and the pictures taken every 20 ms. Otherwise the thread blocks until
    // IQ comes (no signal: no wake-ups at all).
    bool active() {
        if (!rx) return false;
        std::lock_guard<std::mutex> g(mu);
        return v.pictureRev > 0 && std::chrono::steady_clock::now() - lastPic < std::chrono::seconds(8);
    }
    void loop() {
        std::unique_lock<std::mutex> l(qm);
        auto lastPoll = std::chrono::steady_clock::time_point{};
        for (;;) {
            const auto ready = [&] { return quit || reset || !q.empty(); };
            if (q.empty() && !quit && !reset) {
                l.unlock();
                const bool act = active();
                l.lock();
                if (act) cv.wait_for(l, std::chrono::milliseconds(20), ready);
                else cv.wait(l, ready);
            }
            if (quit) { l.unlock(); drop(); return; }
            if (reset) {
                reset = false;
                l.unlock();
                drop();
                l.lock();
                continue;
            }
            std::vector<std::complex<float>> x;
            if (!q.empty()) { x = std::move(q.front()); q.pop_front(); queued -= x.size(); }
            busy = true;
            const double fs = rate;
            l.unlock();
            if (!x.empty() && fs > 0) {
                if (!rx) { rx = std::make_unique<KavlRx>(fs, -1); if (!rx->start()) { std::lock_guard<std::mutex> g(mu); v.audioError = rx->error(); rx.reset(); } }
                if (rx) rx->push(x.data(), x.size());
            }
            if (rx && std::chrono::steady_clock::now() - lastPoll >= std::chrono::milliseconds(15)) {   // (feeds can come much more often than that)
                lastPoll = std::chrono::steady_clock::now();
                pictures();
                playAudio();
            }
            l.lock();
            busy = false;
            idle.notify_all();
        }
    }
    void drop() { if (rx) { rx->stop(); rx.reset(); } out.reset(); }
};

KavlLane::KavlLane() : p_(new Impl) { p_->start(); }
KavlLane::~KavlLane() { p_->stopThread(); }

void KavlLane::configure(double r) {
    Impl& m = *p_;
    { std::lock_guard<std::mutex> l(m.qm); m.q.clear(); m.queued = 0; m.rate = r; m.reset = true; }
    m.cv.notify_all();
}
void KavlLane::clear() {
    std::lock_guard<std::mutex> g(p_->mu);
    p_->v = KavlView();
}
void KavlLane::setPlay(float volume, bool muted, bool silent) {
    std::lock_guard<std::mutex> g(p_->mu);
    p_->volume = volume; p_->muted = muted; p_->silent = silent;
}
void KavlLane::feed(const std::complex<float>* iq, size_t n) {
    Impl& m = *p_;
    if (n == 0) return;
    {
        std::lock_guard<std::mutex> l(m.qm);
        if (m.rate <= 0) return;
        if (m.queued > (size_t)(m.rate * kMaxQueuedSec)) { m.q.clear(); m.queued = 0; }
        m.queued += n;
        m.q.emplace_back(iq, iq + n);
    }
    m.cv.notify_one();
}
void KavlLane::flush() {
    Impl& m = *p_;
    std::unique_lock<std::mutex> l(m.qm);
    m.idle.wait_for(l, std::chrono::seconds(30), [&] { return m.q.empty() && !m.busy && !m.reset; });
}
KavlView KavlLane::view() const {
    std::lock_guard<std::mutex> g(p_->mu);
    KavlView v = p_->v;
    v.on = v.pictureRev > 0 && std::chrono::duration<double>(std::chrono::steady_clock::now() - p_->lastPic).count() <= kHoldSec;
    return v;
}

}  // namespace kaalapp
