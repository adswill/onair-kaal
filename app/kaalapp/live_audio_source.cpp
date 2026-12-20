// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

#include "live_audio_source.h"
#include "dect2/audio/audioin.h"
#include "dect2/audio/audioout.h"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <future>
#include <sstream>

namespace kaalapp {

// ---- settings -------------------------------------------------------------------------------------------------------------
void LiveSettings::sanitize() {
    gainDb = std::max(-20.f, std::min(20.f, gainDb));
    gateDb = std::max(-80.f, std::min(-10.f, gateDb));
    for (char& c : device) if (c == '\n' || c == '\r') c = ' ';
}
std::string LiveSettings::text() const {
    std::ostringstream o;
    o << "device=" << device << "\ngainDb=" << gainDb << "\nstereo=" << (stereo ? 1 : 0) << "\nmonitor=" << (monitor ? 1 : 0)
      << "\ngate=" << (gate ? 1 : 0) << "\ngateDb=" << gateDb << "\n";
    return o.str();
}
LiveSettings LiveSettings::parse(const std::string& text) {
    LiveSettings s;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        char* e = nullptr;
        const double d = strtod(v.c_str(), &e);
        const bool ok = e != v.c_str() && !*e;
        if (k == "device") s.device = v;
        else if (k == "gainDb") { if (ok) s.gainDb = (float)d; }
        else if (k == "stereo") { if (ok) s.stereo = d != 0; }
        else if (k == "monitor") { if (ok) s.monitor = d != 0; }
        else if (k == "gate") { if (ok) s.gate = d != 0; }
        else if (k == "gateDb") { if (ok) s.gateDb = (float)d; }
    }
    s.sanitize();
    return s;
}

// ---- the source -----------------------------------------------------------------------------------------------------------
// The monitor output. Opening a sound card can take a few hundred ms: it is opened on its own thread, not the generator's (that left a gap on
// air), and a failed open is tried again after 5 s instead of on every block.
struct LiveAudioSource::Mon {
    dect2::AudioOut out;
    bool on = false;
    std::chrono::steady_clock::time_point retryAt{};
    std::future<bool> opening;   // after out: destroyed first, so a pending open finishes before out goes
    void settle() { if (opening.valid() && opening.wait_for(std::chrono::seconds(0)) == std::future_status::ready) { on = opening.get(); if (!on) retryAt = std::chrono::steady_clock::now() + std::chrono::seconds(5); } }
};

LiveAudioSource::LiveAudioSource() : ring_(1 << 19) {}   // 10.9 s: a whole live segment and room to spare
LiveAudioSource::~LiveAudioSource() { stopCapture(); if (mon_) { if (mon_->opening.valid()) mon_->on = mon_->opening.get(); mon_->out.stop(); } }

bool LiveAudioSource::startCapture(const std::string& deviceId, std::string& err) {
    stopCapture();
    auto in = std::make_shared<dect2::AudioIn>();
    if (!in->start(dect2::AudioIn::Mic, 48000, deviceId, 0, err)) return false;
    setInputRate(48000);
    stopReq_ = false;
    capturing_ = true;
    cap_ = std::thread([this, in] {
        std::vector<float> b(2 * 1024);
        while (!stopReq_.load()) {
            const int n = in->readAvailable(b.data(), 1024);
            if (n > 0) {
                meter(b.data(), (size_t)n, dbToGain(gainDb_.load()));   // the level shows whether or not we are on air
                if (onAir_.load()) push(b.data(), (size_t)n);
            } else std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        in->stop();
    });
    return true;
}

void LiveAudioSource::stopCapture() {
    stopReq_ = true;
    if (cap_.joinable()) cap_.join();
    capturing_ = false;
}

void LiveAudioSource::beginLive() {
    float f[2];
    for (size_t n = ring_.size(); n > 0; n--) ring_.pop(f, 1);
    primed_ = false;
    rs_.reset();
    resetCounters();
    trim_ = 0; trimI_ = 0; sinceSteer_ = 0; rsDirty_ = true;
    onAir_ = true;
}

void LiveAudioSource::meter(const float* st, size_t frames, float gain) {
    double sq = 0;
    float pk = 0;
    for (size_t i = 0; i < frames * 2; i++) {
        const float v = std::fabs(st[i] * gain);
        if (v >= 1.f) clip_.store(true);
        pk = std::max(pk, std::min(v, 1.f));
        sq += (double)v * v;
    }
    const float old = peakDb_.load(), db = linToDb(pk);
    peakDb_.store(db > old ? db : std::max(db, old - 1.5f));   // peak hold with a slow fall
    rmsDb_.store(linToDb(frames ? (float)std::sqrt(sq / (frames * 2)) : 0.f));
}

void LiveAudioSource::process(float* st, size_t frames) {
    const float g = dbToGain(gainDb_.load());
    const bool mono = !stereo_.load();
    double sq = 0;
    float pk = 0;
    bool clip = false;
    if (gateOn_.load()) {   // block gate: open while the block's RMS (after gain) is above the threshold; the gain is smoothed so it does not click
        double e = 0;
        for (size_t i = 0; i < frames * 2; i++) { const double v = st[i] * g; e += v * v; }
        const bool open = linToDb((float)std::sqrt(e / std::max<size_t>(1, frames * 2))) >= gateDb_.load();
        const float target = open ? 1.f : 0.f, k = 0.002f;
        for (size_t i = 0; i < frames; i++) { gateGain_ += (target - gateGain_) * k; st[i * 2] *= gateGain_; st[i * 2 + 1] *= gateGain_; }
    } else gateGain_ = 1.f;
    for (size_t i = 0; i < frames; i++) {
        float l = st[i * 2] * g, r = st[i * 2 + 1] * g;
        if (mono) l = r = 0.5f * (l + r);
        if (std::fabs(l) >= 1.f || std::fabs(r) >= 1.f) clip = true;   // the input was hot: the limiter is working
        l = softLimit(l);
        r = softLimit(r);
        st[i * 2] = l; st[i * 2 + 1] = r;
        pk = std::max(pk, std::max(std::fabs(l), std::fabs(r)));
        sq += (double)l * l + (double)r * r;
    }
    if (capturing_.load()) return;   // the capture thread meters the device as it arrives
    const float rms = frames ? (float)std::sqrt(sq / (frames * 2)) : 0.f;
    const float oldPk = peakDb_.load(), pkDb = linToDb(pk);
    peakDb_.store(pkDb > oldPk ? pkDb : std::max(pkDb, oldPk - 1.5f));   // peak hold with a slow fall
    rmsDb_.store(linToDb(rms));
    if (clip) clip_.store(true);
}

void LiveAudioSource::steerDrift() {
    const double rate = inRate_.load();
    const double target = driftTarget_.load(), left = (double)ring_.size() / rate, err = left - target;
    if (err > kDriftSkipSec) {   // a stall left seconds behind: drop them once (counted) instead of sending late audio for the rest of the broadcast
        const size_t drop = (size_t)((left - target) * rate);
        float f[2];
        for (size_t i = 0; i < drop; i++) ring_.pop(f, 1);
        overruns_ += drop;
        trimI_ = 0;
    } else {
        // proportional + integral on the seconds left (per 4.8 s segment): 0.1 s too many is 0.5 % faster at once, and a steady drift is
        // learned by the integral. Simulated over drifts of -0.5 to +0.5 %: what is left stays between 0.15 and 0.4 s, no skip.
        constexpr double kP = 0.05, kI = 0.005;   // per second of backlog
        trimI_ = std::max(-kDriftMaxTrim, std::min(kDriftMaxTrim, trimI_ + kI * err));
        trim_ = std::max(-kDriftMaxTrim, std::min(kDriftMaxTrim, kP * err + trimI_));
    }
    rs_.setRatio(rate * (1.0 + trim_), 48000.0);
}

size_t LiveAudioSource::read(float* x, size_t frames) {
    if (rsDirty_.exchange(false)) rs_.setRatio(inRate_.load() * (1.0 + trim_), 48000.0);
    auto pop = [this](float f[2]) { return ring_.pop(f, 1) == 1; };
    // wait for a first fill of 100 ms so the very first block is not mostly silence (that wait is not counted as an underrun)
    if (!primed_.load()) {
        if (ring_.size() >= (size_t)((lowLatency_.load() ? 0.02 : 0.1) * inRate_.load())) primed_ = true;
        else { std::fill(x, x + frames * 2, 0.f); return frames; }
    }
    size_t got = 0;
    for (; got < frames; got++) if (!rs_.next(pop, x + got * 2)) break;
    if (got < frames) {
        std::fill(x + got * 2, x + frames * 2, 0.f);
        underruns_++;
        silence_ += frames - got;
        primed_ = false;
        rs_.reset();
    }
    // a segment-sized read (KAAL-M takes 4.8 s at a time): the ring now holds the drift. KAAL-AM / USB read 0.4 s pieces: steer once per
    // segment's worth of them (before, their drift was never corrected and a fast sound card filled the ring in about 10 hours)
    sinceSteer_ += frames;
    if (lowLatency_.load()) sinceSteer_ = 0;
    else if (frames >= 24000 || sinceSteer_ >= (size_t)(kKaalmLiveSegmentSeconds * 48000 * 0.95)) { steerDrift(); sinceSteer_ = 0; }
    process(x, frames);
    if (monitor_.load()) {
        if (!mon_) mon_ = std::make_unique<Mon>();
        mon_->settle();
        if (!mon_->on && !mon_->opening.valid() && std::chrono::steady_clock::now() >= mon_->retryAt) {
            mon_->out.setMonitorRole(true);
            Mon* m = mon_.get();
            mon_->opening = std::async(std::launch::async, [m] { return m->out.start(48000, 2); });
        }
        if (mon_->on) mon_->out.write(x, (int)frames);
    } else if (mon_) {
        mon_->settle();
        if (mon_->on) { mon_->out.stop(); mon_->on = false; }
    }
    return frames;
}

}  // namespace kaalapp
