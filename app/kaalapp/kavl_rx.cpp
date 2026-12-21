// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
#include "kavl_rx.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <thread>

struct KavlRx::Source : IqSource {
    explicit Source(double fs) : fs_(fs) {}
    bool start(Sink s) override {
        std::lock_guard<std::mutex> lk(m_);
        sink_ = std::move(s);
        return true;
    }
    void stop() override {
        std::lock_guard<std::mutex> lk(m_);
        sink_ = nullptr;
        stopped_ = true;
    }
    double sampleRate() const override { return fs_; }
    std::string name() const override { return "the app"; }
    void push(const kavl::cf* x, size_t n) {
        while (backlogSec && backlogSec() > 0.5 && !stopped_) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        Sink s;
        {
            std::lock_guard<std::mutex> lk(m_);
            s = sink_;
        }
        if (s) s(x, n);
    }
    double fs_;
    std::mutex m_;
    Sink sink_;
    std::atomic<bool> stopped_{false};
};

KavlRx::KavlRx(double sampleRate, int profile) : eng_(player_), fs_(sampleRate), profile_(profile) {}
KavlRx::~KavlRx() { stop(); }

bool KavlRx::start() {
    auto s = std::make_unique<Source>(fs_);
    src_ = s.get();
    if (!eng_.start(std::move(s), profile_)) {
        src_ = nullptr;
        return false;
    }
    return true;
}

void KavlRx::stop() {
    if (src_) src_->stopped_ = true;
    eng_.stop();
    src_ = nullptr;
}

void KavlRx::push(const kavl::cf* x, size_t n) {
    if (src_) src_->push(x, n);
}

size_t KavlRx::readAudio(float* out, size_t frames) { return player_.readAudio(out, frames); }

bool KavlRx::latestPicture(Picture& p) {
    std::lock_guard<std::mutex> lk(player_.picture().m);
    if (!player_.picture().fresh || player_.picture().w <= 0) return false;
    const int w = player_.picture().w, h = player_.picture().h;
    player_.picture().fresh = false;
    if (player_.picture().nv12.size() < static_cast<size_t>(w) * h + static_cast<size_t>(w) * h / 2) return false;
    p.w = w;
    p.h = h;
    p.nv12.swap(player_.picture().nv12);   // the buffers change hands: no copy (the player reuses ours for the next picture)
    return true;
}
