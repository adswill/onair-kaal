// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KAAL-HF in the app's receiver: messages and files in one USB voice channel (dect2/kaalhf/kaalhf.h, carousel.h). Two receivers listen side by
// side: the radio tuned as for USB (the channel starts at the dial), and tuned to the middle of the signal, as a click on the waterfall does.
// They run on their own thread in async mode: searching costs a few per cent of a core, in lumps a feeding thread should not wait for.
#pragma once
#include "dect2/common/ring.h"
#include "send_file.h"
#include <memory>
#include <string>
#include <vector>

namespace kaalapp {

constexpr double kKaalHfLoHz = 300, kKaalHfHiHz = 3000, kKaalHfMiddleHz = 1600;

struct KaalHfView {
    bool on = false;                        // a frame was decoded lately
    std::string speed;                      // "Very weak" .. "Fast"
    float snrDb = 0;
    std::string callsign, station;          // of the newest item
    std::vector<std::string> texts;         // newest first, at most 5
    KaalmFile file;                         // the newest whole file (documents and pictures only)
    int have = 0, need = 0;                 // pieces of the item being received (need 0: none)
};

class HfLane {
public:
    HfLane();
    ~HfLane();
    void configure(double inputRateHz);     // starts the receivers over; what was received stays
    void clear();                           // forgets what was received too
    void setAsync(bool on);
    void feed(const dect2::cf32* iq, size_t n);
    void flush();                           // waits for what was fed
    KaalHfView view() const;
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

}  // namespace kaalapp
