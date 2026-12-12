// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#include "web_source.h"
#include "playlist_source.h"
#include "app_log.h"
#include <chrono>

namespace kaalapp {

constexpr double kWebAheadSec = kKaalmLiveSegmentSeconds + 1.0;   // what a web stream keeps ready

std::string webAddress(std::string t) {
    while (!t.empty() && (t.back() == ' ' || t.back() == '\t')) t.pop_back();
    while (!t.empty() && (t.front() == ' ' || t.front() == '\t')) t.erase(t.begin());
    if (!t.empty() && t.find("://") == std::string::npos) t = "http://" + t;
    return t;
}

void WebStreamSource::start(const std::string& url) {
    stop();
    quit_ = false;
    setInputRate(48000);
    setDriftTarget(kWebAheadSec - kKaalmLiveSegmentSeconds);
    { std::lock_guard<std::mutex> lk(mu_); status_ = "Connecting..."; title_.clear(); }
    th_ = std::thread([this, u = webAddress(url)] { run(u); });
}

void WebStreamSource::stop() {
    quit_ = true;
    if (th_.joinable()) th_.join();
}

std::string WebStreamSource::status() const { std::lock_guard<std::mutex> lk(mu_); return status_; }
std::string WebStreamSource::title() const { std::lock_guard<std::mutex> lk(mu_); return title_; }

void WebStreamSource::run(std::string url) {
    const auto nap = [this](int ms) { for (; ms > 0 && !quit_; ms -= 20) std::this_thread::sleep_for(std::chrono::milliseconds(20)); };
    std::vector<float> block(2 * 2400);
    while (!quit_) {
        TrackDecoder d;
        d.setInterrupt(&quit_);
        std::string err;
        if (!d.open(url, 48000, err)) {
            if (quit_) break;
            const char* why = url.rfind("https://", 0) == 0 ? "Cannot open this address. If it has an http:// version, try that." : "Cannot open this address (AAC streams are not supported). Trying again...";
            bool changed;
            { std::lock_guard<std::mutex> lk(mu_); changed = status_ != why; status_ = why; }
            if (changed) logLine("web stream: cannot open");   // once, not every 3 s for as long as the station is down
            nap(3000);
            continue;
        }
        { std::lock_guard<std::mutex> lk(mu_); status_ = "Playing"; }
        while (!quit_) {
            // The transmitter waits for a whole live segment before it makes one, so keep that much and a little more ready; a server that
            // sends faster than it plays waits here. (At 0.8 s every segment waited out its timeout and went out almost silent.)
            if (bufferSeconds() > kWebAheadSec) { nap(20); continue; }
            const int n = d.read(block.data(), 2400);
            if (n <= 0) break;
            push(block.data(), (size_t)n);
            const std::string t = d.streamTitle();
            if (!t.empty()) { std::lock_guard<std::mutex> lk(mu_); title_ = t; }
        }
        if (quit_) break;
        { std::lock_guard<std::mutex> lk(mu_); status_ = "The stream stopped. Connecting again..."; }
        nap(1000);
    }
}

}  // namespace kaalapp
