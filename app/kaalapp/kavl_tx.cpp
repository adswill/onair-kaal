// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
#include "kavl_tx.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <thread>

struct KavlTx::Sink : IqSink {
    Sink(double rate, bool once, double holdSec) : rate_(rate), once_(once), hold_(holdSec) {}
    bool open(const std::atomic<bool>& quit, std::string&) override {
        quit_ = &quit;
        return true;
    }
    bool write(const kavl::cf* x, size_t n, bool mirror) override {
        std::unique_lock<std::mutex> lk(m_);
        const size_t hold = static_cast<size_t>(rate_ * hold_);
        // sleep until the reader has made room (take() wakes it); the timeout only catches a quit flag that nobody signals
        while (queued_ > hold && !(quit_ && *quit_) && !closed_) space_.wait_for(lk, std::chrono::milliseconds(100));
        if (closed_) return false;
        std::vector<kavl::cf> c(x, x + n);
        if (mirror) for (auto& v : c) v = std::conj(v);
        queued_ += n;
        q_.push_back(std::move(c));
        data_.notify_one();
        return true;
    }
    void close() override {
        std::lock_guard<std::mutex> lk(m_);
        ended_ = true;
        data_.notify_all();
    }
    void shut() {
        std::lock_guard<std::mutex> lk(m_);
        closed_ = true;
        space_.notify_all();
        data_.notify_all();
    }
    double rate() const override { return rate_; }
    bool realtime() const override { return false; }
    bool once() const override { return once_; }
    std::string describe() const override { return "the app"; }
    size_t take(kavl::cf* out, size_t max) {
        std::lock_guard<std::mutex> lk(m_);
        size_t n = 0;
        while (n < max && !q_.empty()) {   // whole chunks are copied straight out: no per-sample queue work
            const std::vector<kavl::cf>& c = q_.front();
            const size_t k = std::min(max - n, c.size() - off_);
            std::copy(c.begin() + static_cast<long>(off_), c.begin() + static_cast<long>(off_ + k), out + n);
            n += k;
            off_ += k;
            if (off_ == c.size()) { q_.pop_front(); off_ = 0; }
        }
        queued_ -= n;
        if (n) space_.notify_one();
        return n;
    }
    // sleeps until there is IQ, the end or a stop (at most ms): the reader does not poll
    void wait(int ms) {
        std::unique_lock<std::mutex> lk(m_);
        data_.wait_for(lk, std::chrono::milliseconds(ms), [&] { return queued_ > 0 || ended_ || closed_; });
    }
    bool done() {
        std::lock_guard<std::mutex> lk(m_);
        return ended_ && queued_ == 0;
    }
    double rate_;
    bool once_;
    double hold_;   // seconds of IQ the modulator may be ahead of the reader
    const std::atomic<bool>* quit_ = nullptr;
    std::mutex m_;
    std::deque<std::vector<kavl::cf>> q_;   // chunks as the modulator wrote them
    size_t off_ = 0, queued_ = 0;           // read position in the first chunk; samples in all
    std::condition_variable space_, data_;
    bool ended_ = false, closed_ = false;
};

KavlTx::KavlTx(const Settings& s) : s_(s) {}
KavlTx::~KavlTx() { stop(); }

bool KavlTx::cameraSupported() {
#ifdef __APPLE__
    return true;
#else
    return false;
#endif
}

std::string KavlTx::cameraWhyNot() {
    return cameraSupported() ? "" : "The camera can be sent on a Mac only (this computer has no camera capture in the program yet).";
}

bool KavlTx::usesPrepare() const {
#ifdef _WIN32
    return s_.source == 0;
#else
    return false;
#endif
}

void KavlTx::prepare() { if (usesPrepare()) eng_.prepare(s_.file, s_.profile, s_.fec); }

std::string KavlTx::message() {
    const auto st = eng_.status();
    if (eng_.running() && !st.message.empty()) {
        if (eng_.live()) {
            const auto fs = eng_.liveStatus();
            if (s_.source == 0) return "sending " + std::filesystem::path(s_.file).filename().string() + ", encoded as it goes, " + std::to_string((long)st.seconds) + " s sent";
            return (s_.camera < 0 ? "sending a test picture live, " : "sending the camera live, ") + std::to_string(fs.videoUnits) + " pictures encoded";
        }
        return st.message;
    }
    const std::string p = eng_.prepareMessage();
    if (!p.empty()) return p;
    if (eng_.live()) {   // the encoder ended without a picture: say why
        const std::string e = eng_.liveError();
        if (eng_.liveStatus().videoUnits == 0 && !e.empty()) return e;
    }
    return st.message;
}

double KavlTx::sampleRate() const { return kavl::kSps * kavl::videoProfile(s_.profile).symRate; }

bool KavlTx::start() {
    if (usesPrepare() && !eng_.ready()) return false;
    const bool live = !usesPrepare();
    sink_ = std::make_shared<Sink>(sampleRate(), s_.source == 0 && !s_.loop, live ? 1.0 : 4.0);
    kavl::station::StationInfo si;
    si.name = s_.station;
    eng_.setStation(si);
    eng_.setStationId(s_.callsign);
    TxEngine::Dest d;
    d.sink = sink_;
    if (!live) return eng_.start(d);
    d.lowDelay = true;
    if (s_.source == 1) return eng_.startLive(d, s_.profile, s_.fec, s_.camera, s_.mic, kavl::videoProfile(s_.profile).fps);
    return eng_.startLiveFile(d, s_.profile, s_.fec, s_.file, s_.loop);
}

void KavlTx::stop() {
    if (sink_) sink_->shut();
    eng_.stop();
}

void KavlTx::wait(int ms) { if (sink_) sink_->wait(ms); }

size_t KavlTx::read(kavl::cf* out, size_t max) { return sink_ ? sink_->take(out, max) : 0; }

bool KavlTx::finished() { return sink_ && sink_->done(); }
