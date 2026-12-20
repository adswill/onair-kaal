// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
#include "kavl_tx.h"

#include <algorithm>
#include <chrono>
#include <thread>

struct KavlTx::Sink : IqSink {
    Sink(double rate, bool once) : rate_(rate), once_(once) {}
    bool open(const std::atomic<bool>& quit, std::string&) override {
        quit_ = &quit;
        return true;
    }
    bool write(const kavl::cf* x, size_t n, bool mirror) override {
        std::unique_lock<std::mutex> lk(m_);
        while (q_.size() > static_cast<size_t>(rate_ * 4.0) && !(quit_ && *quit_) && !closed_) {
            lk.unlock();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            lk.lock();
        }
        if (closed_) return false;
        for (size_t i = 0; i < n; i++) q_.push_back(mirror ? std::conj(x[i]) : x[i]);
        return true;
    }
    void close() override {
        std::lock_guard<std::mutex> lk(m_);
        ended_ = true;
    }
    void shut() {
        std::lock_guard<std::mutex> lk(m_);
        closed_ = true;
    }
    double rate() const override { return rate_; }
    bool realtime() const override { return false; }
    bool once() const override { return once_; }
    std::string describe() const override { return "the app"; }
    size_t take(kavl::cf* out, size_t max) {
        std::lock_guard<std::mutex> lk(m_);
        const size_t n = std::min(max, q_.size());
        for (size_t i = 0; i < n; i++) out[i] = q_[i];
        q_.erase(q_.begin(), q_.begin() + static_cast<long>(n));
        return n;
    }
    bool done() {
        std::lock_guard<std::mutex> lk(m_);
        return ended_ && q_.empty();
    }
    double rate_;
    bool once_;
    const std::atomic<bool>* quit_ = nullptr;
    std::mutex m_;
    std::deque<kavl::cf> q_;
    bool ended_ = false, closed_ = false;
};

KavlTx::KavlTx(const Settings& s) : s_(s) {}
KavlTx::~KavlTx() { stop(); }

void KavlTx::prepare() { eng_.prepare(s_.file, s_.profile, s_.fec); }

std::string KavlTx::message() {
    const auto st = eng_.status();
    if (eng_.running() && !st.message.empty()) return st.message;
    const std::string p = eng_.prepareMessage();
    return p.empty() ? st.message : p;
}

double KavlTx::sampleRate() const { return kavl::kSps * kavl::videoProfile(s_.profile).symRate; }

bool KavlTx::start() {
    if (!eng_.ready()) return false;
    sink_ = std::make_shared<Sink>(sampleRate(), !s_.loop);
    kavl::station::StationInfo si;
    si.name = s_.station;
    eng_.setStation(si);
    eng_.setStationId(s_.callsign);
    TxEngine::Dest d;
    d.sink = sink_;
    return eng_.start(d);
}

void KavlTx::stop() {
    if (sink_) sink_->shut();
    eng_.stop();
}

size_t KavlTx::read(kavl::cf* out, size_t max) { return sink_ ? sink_->take(out, max) : 0; }

bool KavlTx::finished() { return sink_ && sink_->done(); }
