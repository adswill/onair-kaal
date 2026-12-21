// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
#include "kams_lane.h"
#include "dect2/dsp/resampler.h"
#include <algorithm>
#include <cmath>
#include <complex>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

namespace kaalapp {

constexpr size_t kMaxQueued = 48000 * 20;   // the thread fell 20 s behind: start over instead of growing
constexpr size_t kMaxKept = 200;
constexpr double kHoldSec = 0.7;            // a message waits this long for its twin from the next receiver

std::string kamsWire(const std::string& call, const std::string& text) { return call.empty() ? text : call + ": " + text; }
void kamsSplit(const std::string& wire, std::string& call, std::string& text) {
    call.clear(); text = wire;
    const size_t p = wire.find(": ");
    if (p == std::string::npos || p < 3 || p > 8) return;
    for (size_t i = 0; i < p; i++) { const char c = wire[i]; if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '/')) return; }
    call = wire.substr(0, p); text = wire.substr(p + 2);
}

struct KamsLane::Impl {
    std::mutex in;                          // the resampler: the feeding thread, and configure() from a retune
    dect2::RationalResampler rs;
    bool usable = false;
    std::vector<dect2::cf32> b48;
    static constexpr int kTab = 600;
    std::vector<dect2::cf32> tab, zc;

    std::mutex work;                        // the receivers
    struct Rx { std::unique_ptr<dect2::narrow::Receiver> r; double f; };   // f: where it listens, from the centre
    std::vector<Rx> rx;
    double centre = 0;
    uint64_t fed = 0;                       // samples at 48 kHz since the start
    struct Pending { dect2::narrow::RxMessage m; double freq, start, seen; };
    std::vector<Pending> pending;

    mutable std::mutex mu;                  // what was received
    std::vector<KamsMsg> kept;
    KamsView v;

    std::mutex qm;
    std::condition_variable cv, idle;
    std::deque<std::vector<dect2::cf32>> q;
    size_t queued = 0;
    bool busy = false, quit = false, async = false;
    std::thread th;

    void fresh() {
        std::lock_guard<std::mutex> l(work);
        rx.clear();
        // Ultra follows +-40 Hz, Balanced +-150, Fast +-300: the rasters leave a little overlap
        const double raster[3] = {80, 240, 480};
        for (int s = 0; s < 3; s++) {
            const int steps = (int)std::ceil((kKamsSpanHz - (s == 0 ? 40 : s == 1 ? 150 : 300)) / raster[s]);
            for (int i = -steps; i <= steps; i++) rx.push_back({std::make_unique<dect2::narrow::Receiver>(1u << s), i * raster[s]});
        }
        pending.clear();
        fed = 0;
    }
    void run(const std::vector<dect2::cf32>& x) {
        std::lock_guard<std::mutex> l(work);
        std::vector<dect2::cf32> y(x.size());
        const double now0 = (double)fed / 48000.0;
        // The centre is taken out once; the receivers sit on multiples of 80 Hz from it, which is a whole number of turns every 600 samples (a table)
        const std::vector<dect2::cf32>* z = &x;
        if (centre != 0) {
            const double p0 = -2 * 3.14159265358979 * std::fmod(centre * (double)fed / 48000.0, 1.0), dp = -2 * 3.14159265358979 * centre / 48000.0;
            std::complex<double> w(std::cos(p0), std::sin(p0)); const std::complex<double> st(std::cos(dp), std::sin(dp));
            zc.resize(x.size());
            for (size_t i = 0; i < x.size(); i++) { zc[i] = x[i] * dect2::cf32((float)w.real(), (float)w.imag()); w *= st; }
            z = &zc;
        }
        if (tab.empty()) {
            tab.resize(kTab);
            for (int m = 0; m < kTab; m++) tab[(size_t)m] = dect2::cf32((float)std::cos(2 * 3.14159265358979 * m / kTab), (float)-std::sin(2 * 3.14159265358979 * m / kTab));
        }
        for (size_t r = 0; r < rx.size(); r++) {
            const int k = (int)std::lround(rx[r].f / 80.0);
            if (k == 0) rx[r].r->push(z->data(), z->size());
            else {
                int idx = (int)(((long long)k * (long long)(fed % kTab)) % kTab);
                idx = ((idx % kTab) + kTab) % kTab;
                const int step = ((k % kTab) + kTab) % kTab;
                for (size_t i = 0; i < x.size(); i++) { y[i] = (*z)[i] * tab[(size_t)idx]; idx += step; if (idx >= kTab) idx -= kTab; }
                rx[r].r->push(y.data(), y.size());
            }
            const double f = centre + rx[r].f;
            for (auto& m : rx[r].r->take()) pending.push_back({m, f + m.offsetHz, m.startSec, now0});
        }
        fed += x.size();
        const double now = (double)fed / 48000.0;
        std::vector<KamsMsg> out;
        for (size_t i = 0; i < pending.size();) {
            if (now - pending[i].seen < kHoldSec) { i++; continue; }
            const Pending a = pending[i];
            size_t best = i;   // the group of this message: same bytes and speed, close in frequency and time
            std::vector<size_t> grp;
            for (size_t j = 0; j < pending.size(); j++) {
                const Pending& b = pending[j];
                if (b.m.data == a.m.data && b.m.profile == a.m.profile && std::fabs(b.freq - a.freq) < 300 && std::fabs(b.start - a.start) < 0.5) {
                    grp.push_back(j);
                    if (b.m.snrDb > pending[best].m.snrDb) best = j;
                }
            }
            KamsMsg k;
            std::string wire;
            dect2::narrow::messageText(pending[best].m.data, wire);
            kamsSplit(wire, k.call, k.text);
            k.speed = (int)pending[best].m.profile; k.snrDb = pending[best].m.snrDb; k.freqHz = pending[best].freq; k.heardSec = now;
            out.push_back(k);
            for (size_t g = grp.size(); g-- > 0;) pending.erase(pending.begin() + (long)grp[g]);
            i = 0;
        }
        std::lock_guard<std::mutex> g(mu);
        v.nowSec = now;
        if (out.empty()) return;
        for (auto& k : out) { kept.push_back(std::move(k)); v.seq++; }
        if (kept.size() > kMaxKept) kept.erase(kept.begin(), kept.begin() + (long)(kept.size() - kMaxKept));
        v.msgs = std::make_shared<std::vector<KamsMsg>>(kept);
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

KamsLane::KamsLane() : p_(new Impl) { p_->fresh(); }
KamsLane::~KamsLane() { p_->stop(); }

void KamsLane::configure(double r) {
    Impl& m = *p_;
    std::lock_guard<std::mutex> li(m.in);
    { std::lock_guard<std::mutex> l(m.qm); m.q.clear(); m.queued = 0; }
    m.b48.clear();
    m.usable = r >= 8000 && m.rs.configure(r, 48000);
    m.rs.reset();
    m.fresh();
}
void KamsLane::setCentre(double hz) {
    Impl& m = *p_;
    hz = std::max(-20000.0, std::min(20000.0, hz));
    { std::lock_guard<std::mutex> l(m.work); if (hz == m.centre) return; m.centre = hz; }
    m.fresh();
}
void KamsLane::clear() {
    std::lock_guard<std::mutex> g(p_->mu);
    p_->kept.clear();
    p_->v = KamsView();
}
void KamsLane::setAsync(bool on) {
    Impl& m = *p_;
    if (on == m.async) return;
    if (on) { m.async = true; m.th = std::thread([&m] { m.loop(); }); return; }
    flush();
    m.stop();
    m.async = false;
}
void KamsLane::feed(const dect2::cf32* iq, size_t n) {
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
void KamsLane::flush() {
    Impl& m = *p_;
    if (!m.async) return;
    std::unique_lock<std::mutex> l(m.qm);
    m.idle.wait(l, [&] { return m.q.empty() && !m.busy; });
}
KamsView KamsLane::view() const {
    std::lock_guard<std::mutex> g(p_->mu);
    return p_->v;
}

}  // namespace kaalapp
