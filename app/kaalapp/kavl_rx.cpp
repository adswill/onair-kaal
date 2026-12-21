// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
#include "kavl_rx.h"

#include <algorithm>
#include <chrono>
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

void kavlYuvToRgb(const uint8_t* y, const uint8_t* u, const uint8_t* v, int w, int h, std::vector<uint8_t>& rgb) {
    const int cw = (w + 1) / 2;
    rgb.resize(static_cast<size_t>(w) * h * 3);
    for (int r = 0; r < h; r++)
        for (int c = 0; c < w; c++) {   // BT.709, limited range
            const float Y = 1.164f * (y[static_cast<size_t>(r) * w + c] - 16);
            const float U = u[static_cast<size_t>(r / 2) * cw + c / 2] - 128.f, V = v[static_cast<size_t>(r / 2) * cw + c / 2] - 128.f;
            uint8_t* o = &rgb[(static_cast<size_t>(r) * w + c) * 3];
            o[0] = static_cast<uint8_t>(std::clamp(Y + 1.793f * V, 0.f, 255.f));
            o[1] = static_cast<uint8_t>(std::clamp(Y - 0.213f * U - 0.533f * V, 0.f, 255.f));
            o[2] = static_cast<uint8_t>(std::clamp(Y + 2.112f * U, 0.f, 255.f));
        }
}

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
    int w, h;
    {
        std::lock_guard<std::mutex> lk(player_.picture().m);
        if (!player_.picture().fresh || player_.picture().w <= 0) return false;
        w = player_.picture().w;
        h = player_.picture().h;
        y_ = player_.picture().y;
        u_ = player_.picture().u;
        v_ = player_.picture().v;
        player_.picture().fresh = false;
    }
    const int cw = (w + 1) / 2;
    if (y_.size() < static_cast<size_t>(w) * h || u_.size() < static_cast<size_t>(cw) * ((h + 1) / 2)) return false;
    p.w = w;
    p.h = h;
    kavlYuvToRgb(y_.data(), u_.data(), v_.data(), w, h, p.rgb);
    return true;
}
