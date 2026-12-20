// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#include "rig_tx.h"
#include <algorithm>
#include <chrono>
#include <cmath>

namespace kaalapp {

bool RigTxSink::silence(double sec, std::string& err) {
    const size_t n = (size_t)std::llround(sec * inner_->sampleRate());
    std::vector<dect2::cf32> z(std::min<size_t>(n, 4096), dect2::cf32(0, 0));
    for (size_t done = 0; done < n; done += z.size())
        if (!inner_->write(z.data(), std::min(z.size(), n - done), err)) return false;
    return true;
}

void RigTxSink::shiftUp(const dect2::cf32* x, size_t n, double shiftHz, double rate, double& phase, std::vector<dect2::cf32>& out) {
    out.resize(n);
    const double dph = 2 * M_PI * shiftHz / rate;
    for (size_t i = 0; i < n; i++, phase += dph) {
        const float c = (float)std::cos(phase), s = (float)std::sin(phase);
        out[i] = dect2::cf32(x[i].real() * c - x[i].imag() * s, 0.f);
    }
    phase = std::fmod(phase, 2 * M_PI);
}

bool RigTxSink::write(const dect2::cf32* x, size_t n, std::string& err) {
    bool needKey, trip;
    {
        std::lock_guard<std::mutex> l(mu_);
        trip = tripped_;
        needKey = !keyed_;
    }
    if (trip) {
        release();   // joins the watchdog thread: its PTT-off has finished before this returns
        err = "the radio was released: it had been transmitting for longer than the time limit";
        return false;
    }
    if (needKey) {
        if (!rig_->setPtt(true, err)) { err = "could not key the radio: " + err; return false; }
        {
            std::lock_guard<std::mutex> l(mu_);
            keyed_ = true;
            if (cfg_.watchdogSec > 0) { dogStop_ = false; dog_ = std::thread([this] { watch(); }); }
        }
        if (!silence(cfg_.leadSec, err)) { release(); return false; }
    }
    if (cfg_.shiftHz != 0) { shiftUp(x, n, cfg_.shiftHz, inner_->sampleRate(), shiftPhase_, shifted_); x = shifted_.data(); }
    float pk = 0;
    for (size_t i = 0; i < n; i++) pk = std::max(pk, std::fabs(x[i].real()));
    peak_ = pk;
    if (cfg_.meter) *cfg_.meter = pk;
    if (!inner_->write(x, n, err)) { release(); return false; }   // an error never leaves the radio keyed
    return true;
}

void RigTxSink::release() {
    std::thread dog;
    bool wasKeyed = false;
    {
        std::lock_guard<std::mutex> l(mu_);
        dogStop_ = true;
        dog.swap(dog_);
        if (keyed_) { keyed_ = false; wasKeyed = true; }
    }
    cv_.notify_all();
    if (dog.joinable()) dog.join();
    if (!wasKeyed) return;
    std::string e;
    rig_->setPtt(false, e);
    peak_ = 0;
    if (cfg_.meter) *cfg_.meter = 0;
}

void RigTxSink::close() {
    bool k;
    { std::lock_guard<std::mutex> l(mu_); k = keyed_ && !tripped_; }
    if (k) { std::string e; silence(cfg_.tailSec, e); }   // the last sound is out before the radio is released
    release();
    inner_->close();
}

// The watchdog: after watchdogSec keyed, PTT is released from this thread and later writes fail.
void RigTxSink::watch() {
    std::unique_lock<std::mutex> l(mu_);
    if (cv_.wait_for(l, std::chrono::duration<double>(cfg_.watchdogSec), [&] { return dogStop_; })) return;
    keyed_ = false;
    tripped_ = true;   // under the lock, with keyed_: a write never sees "not keyed" without "tripped" and keys again
    l.unlock();
    std::string e;
    rig_->setPtt(false, e);
}

bool TuneRunner::start(std::shared_ptr<RigService> rig, std::function<std::unique_ptr<dect2::TxSink>()> makeSink, const RigTxConfig& c, double toneHz, float level, double seconds, std::string& err) {
    if (running_) { err = "tuning is already on"; return false; }
    join();
    toneHz = std::max(50.0, std::min(toneHz, 3500.0));
    level = std::max(0.01f, std::min(level, 1.f));
    seconds = std::max(0.1, std::min(seconds, 120.0));
    stop_ = false; running_ = true; maxSwr_ = 0; power_ = 0;
    { std::lock_guard<std::mutex> l(mu_); result_ = "tuning"; }
    th_ = std::thread([this, rig, makeSink, c, toneHz, level, seconds] {
        auto sink = std::make_unique<RigTxSink>(rig, makeSink(), c);
        std::string e;
        dect2::TxTune t;
        t.sampleRate = 48000;
        std::string res = "done";
        if (!sink->open(t, e)) res = e;
        else {
            const double fs = sink->sampleRate();
            const size_t total = (size_t)std::llround(seconds * fs);
            std::vector<dect2::cf32> b(4800);
            double ph = 0;
            const double dph = 2 * M_PI * toneHz / fs;
            size_t done = 0;
            while (done < total && !stop_) {
                const size_t n = std::min(b.size(), total - done);
                for (size_t i = 0; i < n; i++, ph += dph) b[i] = dect2::cf32(level * (float)std::cos(ph), level * (float)std::sin(ph));
                if (!sink->write(b.data(), n, e)) { res = e; break; }
                done += n;
                const RigStatus st = rig->status();
                if (st.haveSwr) maxSwr_ = std::max(maxSwr_.load(), st.swr);
                if (st.havePower) power_ = st.power;
            }
            if (stop_ && res == "done") res = "stopped";
        }
        sink->close();   // tail, then PTT off
        { std::lock_guard<std::mutex> l(mu_); result_ = res; }
        running_ = false;
    });
    return true;
}

}  // namespace kaalapp
