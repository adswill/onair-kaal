// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
#include "kaps_lane.h"
#include "dect2/dsp/resampler.h"
#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <thread>

namespace kaalapp {

constexpr size_t kMaxQueued = 48000 * 20;   // the thread fell 20 s behind: start over instead of growing
constexpr size_t kMaxStations = 500;
constexpr double kMovedKm = 0.005;          // a new track point only when the station moved at least this far

struct KapsLane::Impl {
    std::mutex in;                          // the resampler: the feeding thread, and configure() from a retune
    dect2::RationalResampler rs;
    bool usable = false;
    std::vector<dect2::cf32> b48;

    std::mutex work;                        // the bank
    std::unique_ptr<dect2::kaps::Bank> bank;
    uint64_t fed = 0;                       // samples at 48 kHz since the start

    mutable std::mutex mu;                  // what was received
    dect2::kaps::Book book;
    std::map<std::string, std::vector<std::pair<double, double>>> tracks;
    KapsView v;

    std::mutex qm;
    std::condition_variable cv, idle;
    std::deque<std::vector<dect2::cf32>> q;
    size_t queued = 0;
    bool busy = false, quit = false, async = false;
    std::thread th;

    void fresh() {
        std::lock_guard<std::mutex> l(work);
        bank = std::make_unique<dect2::kaps::Bank>();
    }
    void run(const std::vector<dect2::cf32>& x) {
        std::lock_guard<std::mutex> l(work);
        bank->push(x.data(), x.size());
        fed += x.size();
        const double now = (double)fed / 48000.0;
        std::vector<dect2::kaps::Heard> got = bank->take();        std::lock_guard<std::mutex> g(mu);
        v.nowSec = now;
        if (got.empty()) return;
        for (const auto& h : got) {
            book.add(h, now);
            auto& t = tracks[h.beacon.call];
            if (t.empty() || dect2::kaps::distanceKm(t.back().first, t.back().second, h.beacon.lat, h.beacon.lon) >= kMovedKm) {
                t.emplace_back(h.beacon.lat, h.beacon.lon);
                if (t.size() > kKapsTrackMax) t.erase(t.begin());
            }
            v.seq++;
        }
        auto rows = std::make_shared<std::vector<KapsRow>>();
        for (const auto& s : book.list()) {
            KapsRow r;
            r.st = s;
            r.track = tracks[s.beacon.call];
            rows->push_back(std::move(r));
            if (rows->size() >= kMaxStations) break;
        }
        v.rows = std::move(rows);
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

KapsLane::KapsLane() : p_(new Impl) { p_->fresh(); }
KapsLane::~KapsLane() { p_->stop(); }

void KapsLane::configure(double r) {
    Impl& m = *p_;
    std::lock_guard<std::mutex> li(m.in);
    { std::lock_guard<std::mutex> l(m.qm); m.q.clear(); m.queued = 0; }
    m.b48.clear();
    m.usable = r >= 8000 && m.rs.configure(r, 48000);
    m.rs.reset();
    m.fresh();
}
void KapsLane::clear() {
    std::lock_guard<std::mutex> g(p_->mu);
    p_->book.clear();
    p_->tracks.clear();
    p_->v = KapsView();
}
void KapsLane::setAsync(bool on) {
    Impl& m = *p_;
    if (on == m.async) return;
    if (on) { m.async = true; m.th = std::thread([&m] { m.loop(); }); return; }
    flush();
    m.stop();
    m.async = false;
}
void KapsLane::feed(const dect2::cf32* iq, size_t n) {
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
void KapsLane::flush() {
    Impl& m = *p_;
    if (!m.async) return;
    std::unique_lock<std::mutex> l(m.qm);
    m.idle.wait(l, [&] { return m.q.empty() && !m.busy; });
}
KapsView KapsLane::view() const {
    std::lock_guard<std::mutex> g(p_->mu);
    return p_->v;
}

}  // namespace kaalapp
