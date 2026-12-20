// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// What a script says is playing on a station (the API's "nowplaying", docs/API.md): for music that comes in through an audio cable, where
// the program cannot know the songs itself. Set by the window thread, read by the transmitter's producer thread.
#pragma once
#include <cstdint>
#include "dect2/kaalm/guide.h"
#include <chrono>
#include <mutex>
#include <string>
#include <vector>

namespace kaalapp {

class ApiSong {
public:
    // An empty title clears it: the station goes back to its song list (or to no song information).
    void set(const std::string& title, int durationSec, int elapsedSec, const std::vector<std::string>& next) {
        std::lock_guard<std::mutex> l(mu_);
        if (title != title_) counter_++;
        title_ = title; duration_ = durationSec; next_ = next;
        start_ = Clock::now() - std::chrono::seconds(elapsedSec);
    }
    bool active() const { std::lock_guard<std::mutex> l(mu_); return !title_.empty(); }
    std::string title() const { std::lock_guard<std::mutex> l(mu_); return title_; }
    dect2::kaalm::GuideSchedule schedule() const {
        std::lock_guard<std::mutex> l(mu_);
        dect2::kaalm::GuideSchedule g;
        if (title_.empty()) return g;
        dect2::kaalm::GuideTrack now;
        now.counter = counter_; now.title = title_; now.durationSec = (uint16_t)duration_;
        now.startSec = -std::chrono::duration<double>(Clock::now() - start_).count();
        g.tracks.push_back(now);
        double at = now.startSec + duration_;
        for (size_t i = 0; i < next_.size(); i++) {
            dect2::kaalm::GuideTrack t;
            t.counter = (uint16_t)(counter_ + 1 + i); t.title = next_[i];
            t.startSec = at > 0 ? at : 1e6;   // length unknown: it has not started
            if (i > 0) t.startSec = 1e6 + (double)i;
            g.tracks.push_back(t);
        }
        return g;
    }
private:
    using Clock = std::chrono::steady_clock;
    mutable std::mutex mu_;
    std::string title_;
    int duration_ = 0;
    uint16_t counter_ = 0;
    std::vector<std::string> next_;
    Clock::time_point start_{};
};

// The typed now-playing text and text file of one service, changeable while on air (the window thread writes, the producer thread reads).
class TypedNow {
public:
    void set(const std::string& text, const std::string& file) { std::lock_guard<std::mutex> l(mu_); text_ = text; file_ = file; }
    std::string text() const { std::lock_guard<std::mutex> l(mu_); return text_; }
    std::string file() const { std::lock_guard<std::mutex> l(mu_); return file_; }
private:
    mutable std::mutex mu_;
    std::string text_, file_;
};

// A typed text of one service that can change while on air (the window thread writes, the producer thread reads).
class TypedText {
public:
    void set(const std::string& t) { std::lock_guard<std::mutex> l(mu_); text_ = t; }
    std::string text() const { std::lock_guard<std::mutex> l(mu_); return text_; }
private:
    mutable std::mutex mu_;
    std::string text_;
};

}  // namespace kaalapp
