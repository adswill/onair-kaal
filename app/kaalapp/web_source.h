// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// A web stream (Icecast, SHOUTcast or a sound file on a web server) as a live input: a thread downloads and decodes it, the transmitter reads it
// like a microphone. A lost connection is tried again until stop().
#pragma once
#include "live_audio_source.h"
#include <mutex>

namespace kaalapp {

// "stream.example.com:8000/live" -> "http://stream.example.com:8000/live"
std::string webAddress(std::string typed);

class WebStreamSource : public LiveAudioSource {
public:
    ~WebStreamSource() override { stop(); }
    void start(const std::string& url);
    void stop();
    void requestStop() { quit_ = true; }   // ends the download without waiting for the thread (stop() or the destructor joins it later)
    std::string status() const;   // "Playing", "Connecting...", or why not
    std::string title() const;    // the station's now-playing text
private:
    void run(std::string url);
    std::thread th_;
    std::atomic<bool> quit_{false};
    mutable std::mutex mu_;
    std::string status_, title_;
};

}  // namespace kaalapp
