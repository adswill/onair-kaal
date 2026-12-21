// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
#include "kahy_lane.h"
#include "kahy_tx.h"

#include "dect2/audio/audioout.h"
#include "kaan/kahy_phy.h"
#include "kavl/kavl_av.h"
#include "kavl/kavl_resampler.h"
#include "player.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

namespace kaalapp {

constexpr double kHoldSec = 5.0, kMaxQueuedSec = 2.0;

struct KahyLane::Impl {
    mutable std::mutex mu;   // v, volume, muted, silent, lastPic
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

    // worker thread only
    std::unique_ptr<kaan::kahyphy::Rx> rx;
    std::unique_ptr<kavl::av::Demuxer> dmx;
    std::unique_ptr<Player> player;
    kavl::Resampler rs;
    bool resample = false;
    std::unique_ptr<dect2::AudioOut> out;
    long cnt = 0, framesSeen = 0, cwLost = 0;
    double snr = 0;

    void begin() {
        rx = std::make_unique<kaan::kahyphy::Rx>();
        dmx = std::make_unique<kavl::av::Demuxer>();
        player = std::make_unique<Player>();
        player->setStartBufferMs(600);
        player->setFrameMs(200);
        player->start();
        resample = std::abs(rate - KahyTx::kRate) > 0.5;
        if (resample) rs.configure(rate, KahyTx::kRate);
        cnt = framesSeen = cwLost = 0;
    }
    void drop() { if (player) player->stop(); player.reset(); dmx.reset(); rx.reset(); out.reset(); }
    void process(const std::vector<std::complex<float>>& x) {
        const std::complex<float>* p = x.data(); size_t n = x.size();
        std::vector<std::complex<float>> r;
        if (resample) { rs.process(p, n, r); p = r.data(); n = r.size(); }
        rx->process(p, n);
        kaan::kahyphy::RxFrame f;
        while (rx->take(f)) {
            const auto& mc = kahyContainerModcod();
            kavl::RxFrame k;
            k.mc = &mc; k.hdr.seq = (int)(cnt++ & 0xFFFF); k.hdr.fec = 0;
            const size_t nb = f.ok1.size(), bs = (size_t)mc.payloadBytes;
            k.blocks.resize(nb);
            for (size_t i = 0; i < nb; i++) {
                k.blocks[i].ok = f.ok1[i] != 0;
                if (k.blocks[i].ok && (i + 1) * bs <= f.l1.size()) k.blocks[i].bytes.assign(f.l1.begin() + (long)(i * bs), f.l1.begin() + (long)((i + 1) * bs));
                else k.blocks[i].ok = false;
                if (!k.blocks[i].ok) cwLost++;
            }
            framesSeen++; snr = f.snrDb;
            dmx->pushFrame(k);
            auto pk = dmx->take();
            if (!pk.empty()) player->push(std::move(pk));
        }
    }
    void pictures() {
        bool got = false; std::vector<uint8_t> nv; int w = 0, h = 0;
        {
            std::lock_guard<std::mutex> lk(player->picture().m);
            Picture& pic = player->picture();
            if (pic.fresh && pic.w > 0 && pic.nv12.size() >= (size_t)pic.w * pic.h * 3 / 2) { w = pic.w; h = pic.h; pic.fresh = false; nv.swap(pic.nv12); got = true; }
        }
        const auto st = player->status();
        std::lock_guard<std::mutex> g(mu);
        if (got) { v.w = w; v.h = h; v.nv12 = std::make_shared<const std::vector<uint8_t>>(std::move(nv)); v.pictureRev++; lastPic = std::chrono::steady_clock::now(); }
        v.lost = cwLost; v.frames = framesSeen; v.snrDb = snr; v.shown = st.shown; v.skipped = st.late; v.delaySec = st.delaySec;
        v.soundMs = st.soundMs; v.soundGapMs = st.soundGapMs; v.soundLagMs = st.soundLagMs;
        v.profile = "KAHY-TV"; v.station = "KAHY-TV";
    }
    void playAudio() {
        float vol; bool mt, si;
        { std::lock_guard<std::mutex> g(mu); vol = volume; mt = muted; si = silent; }
        float buf[2 * 960];
        for (int i = 0; i < 20; i++) {
            const size_t got = player->readAudio(buf, 960);
            if (!got) break;
            if (si) continue;
            if (!out) { out = std::make_unique<dect2::AudioOut>(); if (!out->start(48000)) { out.reset(); return; } out->setStartThreshold(9600); }
            out->setVolume(vol); out->setMuted(mt);
            if (out->bufferedFrames() > 48000 * 2) out->flush();
            out->write(buf, (int)got);
        }
    }
    bool active() {
        if (!player) return false;
        std::lock_guard<std::mutex> g(mu);
        return v.pictureRev > 0 && std::chrono::steady_clock::now() - lastPic < std::chrono::seconds(8);
    }
    void loop() {
        std::unique_lock<std::mutex> l(qm);
        auto lastPoll = std::chrono::steady_clock::time_point{};
        for (;;) {
            const auto ready = [&] { return quit || reset || !q.empty(); };
            if (q.empty() && !quit && !reset) {
                l.unlock(); const bool act = active(); l.lock();
                if (act) cv.wait_for(l, std::chrono::milliseconds(20), ready); else cv.wait(l, ready);
            }
            if (quit) { l.unlock(); drop(); return; }
            if (reset) { reset = false; l.unlock(); drop(); l.lock(); continue; }
            std::vector<std::complex<float>> x;
            if (!q.empty()) { x = std::move(q.front()); q.pop_front(); queued -= x.size(); }
            busy = true;
            const double fs = rate;
            l.unlock();
            if (!x.empty() && fs >= KahyTx::kRate - 1) { if (!rx) begin(); process(x); }
            if (player && std::chrono::steady_clock::now() - lastPoll >= std::chrono::milliseconds(15)) { lastPoll = std::chrono::steady_clock::now(); pictures(); playAudio(); }
            l.lock();
            busy = false; idle.notify_all();
        }
    }
};

KahyLane::KahyLane() : p_(new Impl) { p_->th = std::thread([this] { p_->loop(); }); }
KahyLane::~KahyLane() {
    { std::lock_guard<std::mutex> l(p_->qm); p_->quit = true; }
    p_->cv.notify_all();
    if (p_->th.joinable()) p_->th.join();
}
void KahyLane::configure(double r) {
    Impl& m = *p_;
    { std::lock_guard<std::mutex> l(m.qm); m.q.clear(); m.queued = 0; m.rate = r; m.reset = true; }
    m.cv.notify_all();
}
void KahyLane::clear() { std::lock_guard<std::mutex> g(p_->mu); p_->v = KavlView(); }
void KahyLane::setPlay(float volume, bool muted, bool silent) { std::lock_guard<std::mutex> g(p_->mu); p_->volume = volume; p_->muted = muted; p_->silent = silent; }
void KahyLane::feed(const std::complex<float>* iq, size_t n) {
    Impl& m = *p_;
    if (n == 0) return;
    {
        std::lock_guard<std::mutex> l(m.qm);
        if (m.rate <= 0) return;
        if (m.queued > (size_t)(m.rate * kMaxQueuedSec)) { m.q.clear(); m.queued = 0; }
        m.queued += n; m.q.emplace_back(iq, iq + n);
    }
    m.cv.notify_one();
}
void KahyLane::flush() {
    Impl& m = *p_;
    std::unique_lock<std::mutex> l(m.qm);
    m.idle.wait_for(l, std::chrono::seconds(30), [&] { return m.q.empty() && !m.busy && !m.reset; });
}
KavlView KahyLane::view() const {
    std::lock_guard<std::mutex> g(p_->mu);
    KavlView v = p_->v;
    v.on = v.pictureRev > 0 && std::chrono::duration<double>(std::chrono::steady_clock::now() - p_->lastPic).count() <= kHoldSec;
    return v;
}

}  // namespace kaalapp
