// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
#include "kasa_lane.h"
#include "dect2/dsp/resampler.h"
#include <algorithm>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

namespace kaalapp {

constexpr double kHoldSec = 120.0;           // after the last good packet the signal still counts as there (a satellite pass has gaps)
constexpr size_t kMaxQueued = 48000 * 20;    // the thread fell 20 s behind: start over instead of growing

struct KasaLane::Impl {
    std::mutex in;                           // the resampler: the feeding thread, and configure() from a retune
    dect2::RationalResampler rs;
    bool usable = false;
    std::vector<dect2::cf32> b48;

    mutable std::mutex work;                 // the receiver
    std::unique_ptr<dect2::kasa::Receiver> rx;
    uint64_t fed = 0, heardAt = 0;           // samples at 48 kHz since the start; when the packet count last grew
    int packets = 0;

    std::mutex qm;
    std::condition_variable cv, idle;
    std::deque<std::vector<dect2::cf32>> q;
    size_t queued = 0;
    bool busy = false, quit = false, async = false;
    std::thread th;

    void fresh() { std::lock_guard<std::mutex> l(work); rx = std::make_unique<dect2::kasa::Receiver>(); packets = 0; }
    void run(const std::vector<dect2::cf32>& x) {
        std::lock_guard<std::mutex> l(work);
        rx->push(x.data(), x.size());
        fed += x.size();
        const int n = rx->packets();
        if (n != packets) { packets = n; heardAt = fed; }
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

KasaLane::KasaLane() : p_(new Impl) { p_->fresh(); }
KasaLane::~KasaLane() { p_->stop(); }

void KasaLane::configure(double r) {
    Impl& m = *p_;
    std::lock_guard<std::mutex> li(m.in);
    { std::lock_guard<std::mutex> l(m.qm); m.q.clear(); m.queued = 0; }
    m.b48.clear();
    m.usable = r >= 8000 && m.rs.configure(r, 48000);
    m.rs.reset();
}
void KasaLane::clear() {
    Impl& m = *p_;
    m.fresh();
    std::lock_guard<std::mutex> l(m.work);
    m.fed = m.heardAt = 0;
}
void KasaLane::setAsync(bool on) {
    Impl& m = *p_;
    if (on == m.async) return;
    if (on) { m.async = true; m.th = std::thread([&m] { m.loop(); }); return; }
    flush();
    m.stop();
    m.async = false;
}
void KasaLane::feed(const dect2::cf32* iq, size_t n) {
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
    (void)late;   // the receiver finds its tone again by itself: no reset
    m.cv.notify_one();
}
void KasaLane::flush() {
    Impl& m = *p_;
    if (!m.async) return;
    std::unique_lock<std::mutex> l(m.qm);
    m.idle.wait(l, [&] { return m.q.empty() && !m.busy; });
}
KasaView KasaLane::view() const {
    std::lock_guard<std::mutex> l(p_->work);
    KasaView o;
    o.v = p_->rx->view();
    o.on = o.v.packets > 0 && (double)(p_->fed - p_->heardAt) / 48000.0 <= kHoldSec;
    return o;
}

}  // namespace kaalapp
