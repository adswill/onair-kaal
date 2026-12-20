// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KACW in the app's receiver: Morse, Ear and Machine text in one USB voice channel (dect2/kacw/kacw.h, docs/KACW.md). The pitch of a keyed
// signal is found by itself (ToneFinder), its speed too; Machine tries a few speeds. Only used when the Listen mode is KACW (a keyed signal
// is nothing to look for in every channel). It runs on its own thread in async mode.
#pragma once
#include "dect2/common/ring.h"
#include <memory>
#include <string>
#include <vector>

namespace kaalapp {

struct KacwView {
    bool on = false;                        // something was heard in the last half minute
    std::string morse, ear;                 // the text so far (the newest 600 characters); '~' is a blip pattern that is no letter
    std::vector<std::string> machine;       // "CALLSIGN: text" of each frame that passed its check, newest first, at most 8
    int tones = 0;                          // keyed signal: 1 tone (Morse), 2 tones (Ear), 0 none seen
    double pitchHz = 0, wpm = 0, snrDb = 0;
};

class KacwLane {
public:
    KacwLane();
    ~KacwLane();
    void configure(double inputRateHz);     // starts over; what was received stays
    void clear();                           // forgets what was received too
    void setAsync(bool on);
    void feed(const dect2::cf32* iq, size_t n);
    void flush();                           // waits for what was fed
    KacwView view() const;
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

}  // namespace kaalapp
