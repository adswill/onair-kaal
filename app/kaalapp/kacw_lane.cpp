// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
#include "kacw_lane.h"
#include "dect2/dsp/resampler.h"
#include "dect2/kacw/kacw.h"
#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

namespace kaalapp {
namespace kc = dect2::kacw;

constexpr double kHoldSec = 30.0;
constexpr size_t kMaxQueued = 48000 * 20;   // the thread fell 20 s behind: start over instead of growing
constexpr size_t kKeepChars = 600;
constexpr double kMachineWpm[] = {10, 15, 20, 25, 30, 40};   // Machine needs the sender's speed: one receiver for each
constexpr double kPeakDb = 10;

struct KacwLane::Impl {
    std::mutex in;                          // the resampler: the feeding thread, and configure()
    dect2::RationalResampler rs;
    bool usable = false;
    std::vector<dect2::cf32> b48;

    std::mutex work;                        // the receivers
    kc::ToneFinder tf;
    std::unique_ptr<kc::KeyedRx> morse, ear;
    std::vector<std::unique_ptr<kc::MachineRx>> mach;
    uint64_t fed = 0, tuned = 0;            // samples at 48 kHz since the start, and when the pitch was last looked for
    int tones = 0;
    double pitchHz = 0;

    mutable std::mutex mu;                  // what was received
    KacwView v;
    double heardAt = -1e9, now = 0;

    std::mutex qm;
    std::condition_variable cv, idle;
    std::deque<std::vector<dect2::cf32>> q;
    size_t queued = 0;
    bool busy = false, quit = false, async = false;
    std::thread th;

    void fresh() {
        std::lock_guard<std::mutex> l(work);
        tf.reset();
        kc::KeyedConfig m; m.key = {20, 0}; m.autoSpeed = true; m.lowHz = 700;
        morse = std::make_unique<kc::KeyedRx>(m);
        kc::KeyedConfig e = m; e.ear = true; e.lowHz = 600; e.highHz = 800;
        ear = std::make_unique<kc::KeyedRx>(e);
        mach.clear();
        for (double w : kMachineWpm) { kc::MachineParams p; p.wpm = w; mach.push_back(std::make_unique<kc::MachineRx>(p)); }
        fed = tuned = 0; tones = 0; pitchHz = 0;
    }
    void keep(std::string& s, const std::string& add) {
        s += add;
        if (s.size() > kKeepChars) s.erase(0, s.size() - kKeepChars);
    }
    void run(const std::vector<dect2::cf32>& x) {
        std::lock_guard<std::mutex> l(work);
        tf.push(x.data(), x.size());
        morse->push(x.data(), x.size());
        ear->push(x.data(), x.size());
        for (auto& m : mach) m->push(x.data(), x.size());
        fed += x.size();
        if (fed - tuned >= 24000) {   // twice a second: where are the tones
            tuned = fed;
            const std::vector<kc::Peak> pk = tf.peaks(3);
            if (!pk.empty() && pk[0].db >= kPeakDb) {
                const bool two = pk.size() > 1 && pk[1].db >= kPeakDb && std::fabs(pk[0].hz - pk[1].hz) >= 120 && std::fabs(pk[0].hz - pk[1].hz) <= 400;
                tones = two ? 2 : 1;
                if (two) ear->tune(std::min(pk[0].hz, pk[1].hz), std::max(pk[0].hz, pk[1].hz)); else morse->tune(pk[0].hz, pk[0].hz);
                pitchHz = two ? std::min(pk[0].hz, pk[1].hz) : pk[0].hz;
            }
        }
        const std::string tm = morse->take(), te = ear->take();   // a keyed receiver hears the other signal's tones too: keep what fits the tones found
        std::vector<kc::MachineFrame> frames;
        for (auto& m : mach) for (kc::MachineFrame& f : m->take()) frames.push_back(std::move(f));
        std::lock_guard<std::mutex> g(mu);
        now = (double)fed / 48000.0;
        bool heard = false;
        if (tones == 1 && !tm.empty()) { keep(v.morse, tm); heard = true; }
        if (tones == 2 && !te.empty()) { keep(v.ear, te); heard = true; }
        for (const kc::MachineFrame& f : frames) {
            const std::string line = f.callsign + ": " + f.text;
            if (v.machine.empty() || v.machine.front() != line) v.machine.insert(v.machine.begin(), line);
            if (v.machine.size() > 8) v.machine.pop_back();
            v.snrDb = f.snrDb;
            heard = true;
        }
        v.tones = tones; v.pitchHz = pitchHz;
        if (tones == 1) { v.wpm = morse->wpm(); v.snrDb = morse->snrDb(); }
        if (tones == 2) { v.wpm = ear->wpm(); v.snrDb = ear->snrDb(); }
        if (heard) heardAt = now;
    }
    void loop() {
        std::unique_lock<std::mutex> l(qm);
        for (;;) {
            cv.wait(l, [&] { return quit || !q.empty(); });
            if (quit) return;
            std::vector<dect2::cf32> x = std::move(q.front());
            q.pop_front();
            queued -= x.size();
            busy = true;
            l.unlock();
            run(x);
            l.lock();
            busy = false;
            idle.notify_all();
        }
    }
    void stop() {
        { std::lock_guard<std::mutex> l(qm); quit = true; }
        cv.notify_all();
        if (th.joinable()) th.join();
        quit = false;
    }
};

KacwLane::KacwLane() : p_(new Impl) { p_->fresh(); }
KacwLane::~KacwLane() { p_->stop(); }

void KacwLane::configure(double r) {
    Impl& m = *p_;
    std::lock_guard<std::mutex> li(m.in);
    { std::lock_guard<std::mutex> l(m.qm); m.q.clear(); m.queued = 0; }
    m.b48.clear();
    m.usable = r >= 8000 && m.rs.configure(r, 48000);
    m.rs.reset();
    m.fresh();
}
void KacwLane::clear() {
    std::lock_guard<std::mutex> g(p_->mu);
    p_->v = KacwView();
    p_->heardAt = -1e9;
}
void KacwLane::setAsync(bool on) {
    Impl& m = *p_;
    if (on == m.async) return;
    if (on) { m.async = true; m.th = std::thread([&m] { m.loop(); }); return; }
    flush();
    m.stop();
    m.async = false;
}
void KacwLane::feed(const dect2::cf32* iq, size_t n) {
    Impl& m = *p_;
    std::lock_guard<std::mutex> li(m.in);
    if (!m.usable) return;
    if (m.rs.passthrough()) m.b48.insert(m.b48.end(), iq, iq + n); else m.rs.process(iq, n, m.b48);
    if (m.b48.size() < 2400) return;   // pieces of 50 ms and more
    std::vector<dect2::cf32> x;
    x.swap(m.b48);
    if (!m.async) { m.run(x); return; }
    bool late = false;
    {
        std::lock_guard<std::mutex> l(m.qm);
        if (m.queued > kMaxQueued) { m.q.clear(); m.queued = 0; late = true; }
        m.queued += x.size();
        m.q.push_back(std::move(x));
    }
    if (late) m.fresh();
    m.cv.notify_one();
}
void KacwLane::flush() {
    Impl& m = *p_;
    if (!m.async) return;
    std::unique_lock<std::mutex> l(m.qm);
    m.idle.wait(l, [&] { return m.q.empty() && !m.busy; });
}
KacwView KacwLane::view() const {
    std::lock_guard<std::mutex> g(p_->mu);
    KacwView v = p_->v;
    v.on = p_->now - p_->heardAt <= kHoldSec;
    return v;
}

}  // namespace kaalapp
