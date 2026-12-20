// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KAMS (text chat) in the app's receiver: the input is brought to 48 kHz and a bank of KA-NARROW receivers (all three speeds each) listens on a raster
// of 80 Hz around the middle of the band (the Ultra receiver follows only 40 Hz either side). Own thread in async mode. A message heard by two
// neighbouring receivers comes out once, from the one with the best SNR.
#pragma once
#include "dect2/common/ring.h"
#include "dect2/narrow/narrow.h"
#include <memory>
#include <string>
#include <vector>

namespace kaalapp {

constexpr double kKamsRasterHz = 80;
constexpr int kKamsSteps = 15;            // receivers: -kKamsSteps .. +kKamsSteps rasters around the band middle: +-1200 Hz

struct KamsMsg {
    std::string text;                     // without the callsign
    std::string call;                     // "" when the sender gave none
    int speed = 0;                        // dect2::narrow::Profile: 0 Ultra, 1 Balanced, 2 Fast
    float snrDb = 0;                      // signal over noise in 2500 Hz
    double freqHz = 0;                    // where the signal sat, from the middle of the input band
    double heardSec = 0;                  // the receiver's clock when it was heard
};
// "CALL: text" is how a callsign travels; kamsWire() makes it, kamsSplit() takes it apart (call empty when there is none)
std::string kamsWire(const std::string& call, const std::string& text);
void kamsSplit(const std::string& wire, std::string& call, std::string& text);

struct KamsView {
    double nowSec = 0;
    std::shared_ptr<const std::vector<KamsMsg>> msgs;   // oldest first; null: nothing heard yet
    uint64_t seq = 0;                                   // grows with every message
    size_t count() const { return msgs ? msgs->size() : 0; }
};

class KamsLane {
public:
    KamsLane();
    ~KamsLane();
    void configure(double inputRateHz);     // starts the receivers over; the messages heard stay
    void clear();                           // forgets the messages too
    void setAsync(bool on);
    void feed(const dect2::cf32* iq, size_t n);
    void flush();                           // waits for what was fed
    KamsView view() const;
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

}  // namespace kaalapp
