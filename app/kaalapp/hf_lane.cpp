// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
#include "hf_lane.h"
#include "dect2/dsp/resampler.h"
#include "dect2/kaalhf/carousel.h"
#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

namespace kaalapp {
using namespace dect2::kaalhf;

// After the last frame the signal still counts as there: a lost Very weak burst is 40 s.
constexpr double kHoldSec = 60.0;
constexpr size_t kMaxQueued = 48000 * 20;   // the thread fell 20 s behind: start over instead of growing

// Text off the air: printable characters and line ends only.
static std::string cleanText(const std::string& t, bool lines) {
    std::string o;
    for (unsigned char c : t) if ((c >= 32 && c != 127) || (lines && c == '\n')) o += (char)c;
    return o;
}

struct HfLane::Impl {
    std::mutex in;                          // the resampler: the feeding thread, and configure() from a retune
    dect2::RationalResampler rs;
    bool usable = false;
    std::vector<dect2::cf32> b48;

    std::mutex work;                        // the receivers
    std::unique_ptr<KaalHfReceiver> rx[2];
    double phase = 0;
    uint64_t fed = 0;                       // samples at 48 kHz since the start
    std::vector<dect2::cf32> moved;

    mutable std::mutex mu;                  // what was received
    Collector col;
    KaalHfView v;
    double heardAt = -1e9, now = 0;

    std::mutex qm;
    std::condition_variable cv, idle;
    std::deque<std::vector<dect2::cf32>> q;
    size_t queued = 0;
    bool busy = false, quit = false, async = false;
    std::thread th;

    void fresh() {
        std::lock_guard<std::mutex> l(work);
        for (auto& r : rx) r = std::make_unique<KaalHfReceiver>();
        phase = 0;
    }
    void run(const std::vector<dect2::cf32>& x) {
        std::lock_guard<std::mutex> l(work);
        moved.resize(x.size());
        const double step = 6.283185307179586 * kKaalHfMiddleHz / 48000.0;
        std::complex<double> osc = std::polar(1.0, phase), turn = std::polar(1.0, step);
        for (size_t i = 0; i < x.size(); i++) { moved[i] = x[i] * dect2::cf32((float)osc.real(), (float)osc.imag()); osc *= turn; }
        phase = std::fmod(phase + step * (double)x.size(), 6.283185307179586);
        rx[0]->push(x.data(), x.size());
        rx[1]->push(moved.data(), moved.size());
        fed += x.size();
        for (auto& r : rx) for (const RxFrame& f : r->take()) if (f.crcOk) take(f);
        std::lock_guard<std::mutex> g(mu);
        now = (double)fed / 48000.0;
    }
    void take(const RxFrame& f) {
        std::shared_ptr<const Item> done;
        std::lock_guard<std::mutex> g(mu);
        if (!col.add(f.payload, done)) return;
        heardAt = (double)fed / 48000.0;
        v.speed = params(f.speed).name;
        v.snrDb = f.snrDb;
        const Collector::Progress p = col.progress().front();
        if (!p.done) { v.have = p.have; v.need = p.need; }
        else {   // show what is still on its way, if anything that was heard lately is
            v.have = v.need = 0;
            for (const auto& o : col.progress()) if (!o.done && p.lastSeen - o.lastSeen < 12) { v.have = o.have; v.need = o.need; break; }
        }
        if (!done) return;
        v.callsign = cleanText(done->callsign, false);
        v.station = cleanText(done->station, false);
        if (done->type == Item::Type::Text) {
            const std::string t = cleanText(done->text(), true);
            if (!t.empty()) v.texts.insert(v.texts.begin(), t);
            if (v.texts.size() > 5) v.texts.pop_back();
        } else {
            const std::string n = safeFileName(done->name);
            if (documentFile(n)) v.file = {n, done->data};
        }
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

HfLane::HfLane() : p_(new Impl) { p_->fresh(); }
HfLane::~HfLane() { p_->stop(); }

void HfLane::configure(double r) {
    Impl& m = *p_;
    std::lock_guard<std::mutex> li(m.in);
    { std::lock_guard<std::mutex> l(m.qm); m.q.clear(); m.queued = 0; }
    m.b48.clear();
    m.usable = r >= 8000 && m.rs.configure(r, 48000);
    m.rs.reset();
    m.fresh();
}
void HfLane::clear() {
    std::lock_guard<std::mutex> g(p_->mu);
    p_->col.clear();
    p_->v = KaalHfView();
    p_->heardAt = -1e9;
}
void HfLane::setAsync(bool on) {
    Impl& m = *p_;
    if (on == m.async) return;
    if (on) { m.async = true; m.th = std::thread([&m] { m.loop(); }); return; }
    flush();
    m.stop();
    m.async = false;
}
void HfLane::feed(const dect2::cf32* iq, size_t n) {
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
void HfLane::flush() {
    Impl& m = *p_;
    if (!m.async) return;
    std::unique_lock<std::mutex> l(m.qm);
    m.idle.wait(l, [&] { return m.q.empty() && !m.busy; });
}
KaalHfView HfLane::view() const {
    std::lock_guard<std::mutex> g(p_->mu);
    KaalHfView v = p_->v;
    v.on = p_->now - p_->heardAt <= kHoldSec;
    if (!v.on) { v.have = v.need = 0; v.speed.clear(); }
    return v;
}

}  // namespace kaalapp
