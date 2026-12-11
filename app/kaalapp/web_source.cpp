// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#include "web_source.h"
#include "playlist_source.h"
#include "app_log.h"
#include <chrono>

namespace kaalapp {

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
            { std::lock_guard<std::mutex> lk(mu_); status_ = why; }
            logLine("web stream: cannot open");
            nap(3000);
            continue;
        }
        { std::lock_guard<std::mutex> lk(mu_); status_ = "Playing"; }
        while (!quit_) {
            if (bufferSeconds() > 0.8) { nap(20); continue; }   // the transmitter takes it as fast as it plays; a server that sends ahead waits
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
