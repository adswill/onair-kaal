// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#include "rig_rx.h"
#include "dect2/audio/audioin.h"
#include <algorithm>
#include <chrono>
#include <cmath>

namespace kaalapp {

namespace {
constexpr int kHalf = 200;   // the filter has 2 * kHalf + 1 taps; only the odd ones are not zero
}

AudioToIq::AudioToIq() {
    h_.assign((size_t)kHalf + 1, 0.f);   // h_[j] is the tap at distance j (odd j only)
    for (int j = 1; j <= kHalf; j += 2) {
        const double w = 0.42 + 0.5 * std::cos(M_PI * j / (kHalf + 1)) + 0.08 * std::cos(2 * M_PI * j / (kHalf + 1));   // Blackman
        h_[(size_t)j] = (float)(2.0 / (M_PI * j) * w);
    }
    reset();
}
void AudioToIq::reset() { hist_.assign((size_t)(2 * kHalf + 1), 0.f); pos_ = 0; }

void AudioToIq::process(const float* x, size_t n, std::vector<std::complex<float>>& out) {
    out.resize(n);
    const size_t L = hist_.size();   // a ring: hist_[pos_] is the newest sample
    for (size_t i = 0; i < n; i++) {
        pos_ = (pos_ + 1) % L;
        hist_[pos_] = x[i];
        auto at = [&](int back) { return hist_[(pos_ + L - (size_t)back) % L]; };   // back 0: the newest
        float q = 0;
        for (int j = 1; j <= kHalf; j += 2) q += h_[(size_t)j] * (at(kHalf + j) - at(kHalf - j));
        out[i] = {at(kHalf), q};   // the sample kHalf ago, with its Hilbert partner
    }
}

struct CardIn { dect2::AudioIn in; bool file = false; };

CardListener::CardListener() { rx_.setSilent(true); rx_.setMode(7); rx_.setAsync(true); rx_.configure(48000); }
CardListener::~CardListener() { stop(); }

bool CardListener::start(const std::string& device, bool realtime, std::string& err) {
    stop();
    auto c = std::make_unique<CardIn>();
    const bool file = device.rfind("file:", 0) == 0;
    c->file = file;
    const bool ok = file ? c->in.start(dect2::AudioIn::File, 48000, device.substr(5), 0, err) : c->in.start(dect2::AudioIn::Mic, 48000, device, 0, err);
    if (!ok) { if (err.empty()) err = "the sound card does not open"; return false; }
    in_ = std::move(c);
    rx_.reset(); rx_.configure(48000);
    iq_.reset();
    fed_ = 0; peak_ = 0; finished_ = false; quit_ = false; running_ = true;
    th_ = std::thread([this, file, realtime] { run(file, realtime); });
    return true;
}

void CardListener::stop() {
    quit_ = true;
    if (th_.joinable()) th_.join();
    if (in_) in_->in.stop();
    in_.reset();
    running_ = false;
}

void CardListener::pushAudio(const float* x, size_t n) {
    float pk = 0;
    for (size_t i = 0; i < n; i++) pk = std::max(pk, std::fabs(x[i]));
    peak_ = pk;
    iq_.process(x, n, buf_);
    for (size_t at = 0; at < n; at += 4096) rx_.feed(buf_.data() + at, std::min<size_t>(4096, n - at));
    fed_ += n;
}

void CardListener::flush() { rx_.flush(); }

void CardListener::run(bool file, bool realtime) {
    std::vector<float> st(2 * 1024), mono(1024);
    const uint64_t total = file ? (uint64_t)(in_->in.fileSeconds() * 48000.0) : 0;
    uint64_t done = 0;
    while (!quit_) {
        int n;
        if (file) {
            n = (int)std::min<uint64_t>(1024, total - done);
            if (n <= 0) break;
            in_->in.read(st.data(), n);
        } else {
            n = in_->in.readAvailable(st.data(), 1024);
            if (n <= 0) { std::this_thread::sleep_for(std::chrono::milliseconds(5)); continue; }
        }
        for (int i = 0; i < n; i++) mono[(size_t)i] = st[(size_t)i * 2];
        pushAudio(mono.data(), (size_t)n);
        done += (uint64_t)n;
        if (file) {
            if (realtime) std::this_thread::sleep_for(std::chrono::microseconds((long)(n * 1e6 / 48000.0)));
            else if (done % 48000 < 1024) rx_.flush();   // about once a second of sound: the receiver's thread never falls far behind
        }
    }
    if (file && !quit_) { rx_.flush(); finished_ = true; }
    running_ = false;
}

}  // namespace kaalapp
