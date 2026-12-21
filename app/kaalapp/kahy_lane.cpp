// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
#include "kahy_lane.h"
#include "kahy_tx.h"

#include "dect2/audio/audioout.h"
#include "kaan/kahy.h"
#include "kava_sound.h"
#include "kavl/kavl_av.h"
#include "kavl/kavl_resampler.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

namespace kaalapp {

constexpr double kHoldSec = 5.0, kMaxQueuedSec = 4.0;

struct KahyLane::Impl {
    mutable std::mutex mu;   // v, volume, muted, silent, lastPic
    KavlView v;
    std::chrono::steady_clock::time_point lastPic{};
    float volume = 1; bool muted = false, silent = false, realTime = true;

    std::mutex qm;
    std::condition_variable cv, idle;
    std::deque<std::vector<std::complex<float>>> q;
    size_t queued = 0;
    double rate = 0;
    bool busy = false, quit = false, reset = false;
    std::thread th;

    // worker thread only
    std::unique_ptr<kaan::kahy::KahyRx> rx;
    kavl::Resampler rs;
    bool resample = false;
    std::unique_ptr<dect2::AudioOut> out;
    std::unique_ptr<kavasound::Decoder> dec;
    struct Shown { kaan::kahy::Frame f; };
    std::deque<kaan::kahy::Frame> frames;
    std::deque<std::pair<double, std::vector<float>>> pcm;   // stream time of the packet, sound
    std::vector<uint8_t> pk; long pkIdx = -1, lastChunk = -1; int pkGot = 0;
    bool haveBase = false; std::chrono::steady_clock::time_point base{};   // wall time of stream time 0 (plus the startup wait)
    long shownCount = 0, lostLayers = 0; uint32_t lastPts = 0; double snr = 0; int level = -1;

    void begin() {
        rx = std::make_unique<kaan::kahy::KahyRx>();
        dec = std::make_unique<kavasound::Decoder>(16);
        resample = std::abs(rate - KahyTx::kRate) > 0.5;
        if (resample) rs.configure(rate, KahyTx::kRate);
        frames.clear(); pcm.clear(); pk.clear(); pkIdx = lastChunk = -1; pkGot = 0; haveBase = false; shownCount = lostLayers = 0; lastPts = 0;
    }
    void drop() { rx.reset(); dec.reset(); out.reset(); frames.clear(); pcm.clear(); }
    void setBase(double streamSec) { if (!haveBase) { haveBase = true; base = std::chrono::steady_clock::now() + std::chrono::milliseconds((long)((kaan::kahy::kStartupSec - streamSec) * 1000)); } }
    void process(const std::vector<std::complex<float>>& x) {
        const std::complex<float>* p = x.data(); size_t n = x.size();
        std::vector<std::complex<float>> r;
        if (resample) { rs.process(p, n, r); p = r.data(); n = r.size(); }
        rx->process(p, n);
        kaan::kahy::SoundChunk sc;
        while (rx->takeSound(sc)) {
            const long k = (long)sc.pts, idx = k / 40;
            setBase(k * 68 / 2000.0);
            if (k % 40 == 0) { pk.assign(sc.data.begin(), sc.data.end()); pkIdx = idx; pkGot = 1; }
            else if (pkIdx == idx && k == lastChunk + 1) { pk.insert(pk.end(), sc.data.begin(), sc.data.end()); pkGot++; }
            else pkIdx = -1;
            lastChunk = k;
            if (pkIdx == idx && pkGot == 40 && dec && dec->ok()) {
                kavl::av::Packet a; a.ptsMs = idx * kavasound::kPacketMs; a.data = pk;
                for (auto& c : dec->decode(a)) pcm.emplace_back(c.ptsMs / 1000.0, std::move(c.pcm));
                pkIdx = -1;
            }
        }
        kaan::kahy::Frame f;
        while (rx->takeFrame(f)) {
            if (f.pts + 90 < lastPts) { frames.clear(); haveBase = false; pcm.clear(); }   // the sender started again
            lastPts = f.pts; setBase(f.pts / 30.0);
            frames.push_back(std::move(f));
        }
        const auto st = rx->status(); snr = st.snrDb;
        lostLayers = 0; for (int l = 0; l < kaan::kahy::kLevels; l++) if (st.locked && !st.layerOk[l]) lostLayers++;
    }
    double now() const { return std::chrono::duration<double>(std::chrono::steady_clock::now() - base).count(); }
    void pictures() {
        bool got = false; std::vector<uint8_t> nv; int lv = -1;
        const double t = realTime ? now() : 1e9;
        while (!frames.empty() && haveBase && frames.front().pts / 30.0 <= t) {   // the newest due picture is shown, older ones are skipped
            auto& f = frames.front();
            const size_t Y = (size_t)kaan::kahy::kW * kaan::kahy::kH;
            nv.assign(Y * 3 / 2, 128);
            std::copy(f.i420.begin(), f.i420.begin() + (long)Y, nv.begin());
            const uint8_t* u = f.i420.data() + Y; const uint8_t* vv = u + Y / 4;
            for (size_t i = 0; i < Y / 4; i++) { nv[Y + 2 * i] = u[i]; nv[Y + 2 * i + 1] = vv[i]; }
            lv = f.level; got = true; shownCount++;
            frames.pop_front();
        }
        const auto st = rx ? rx->status() : kaan::kahy::KahyRx::Status();
        std::lock_guard<std::mutex> g(mu);
        if (got) { v.w = kaan::kahy::kW; v.h = kaan::kahy::kH; v.nv12 = std::make_shared<const std::vector<uint8_t>>(std::move(nv)); v.pictureRev++; lastPic = std::chrono::steady_clock::now(); v.kahyLevel = lv; level = lv; }
        v.lost = lostLayers; v.frames = (long)st.framesShown; v.snrDb = snr; v.shown = shownCount;
        v.profile = "KAHY-TV"; v.station = "KAHY-TV"; v.sound = "KAVA 16 kbit/s stereo";
    }
    void playAudio() {
        float vol; bool mt, si;
        { std::lock_guard<std::mutex> g(mu); vol = volume; mt = muted; si = silent; }
        while (!pcm.empty() && haveBase && (!realTime || pcm.front().first <= now() + 0.1)) {
            auto c = std::move(pcm.front()); pcm.pop_front();
            if (si) continue;
            if (!out) { out = std::make_unique<dect2::AudioOut>(); if (!out->start(48000)) { out.reset(); return; } out->setStartThreshold(9600); }
            out->setVolume(vol); out->setMuted(mt);
            if (out->bufferedFrames() > 48000 * 2) out->flush();
            out->write(c.second.data(), (int)(c.second.size() / 2));
        }
    }
    bool active() {
        if (!rx) return false;
        return !frames.empty() || !pcm.empty();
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
            if (rx && std::chrono::steady_clock::now() - lastPoll >= std::chrono::milliseconds(15)) { lastPoll = std::chrono::steady_clock::now(); pictures(); playAudio(); }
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
void KahyLane::setRealTime(bool on) { std::lock_guard<std::mutex> g(p_->mu); p_->realTime = on; }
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
