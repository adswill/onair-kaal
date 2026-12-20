// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KASA in the app's receiver: telemetry and a progressive picture from a small satellite or balloon (dect2/kasa/kasa.h). One receiver on the input
// as it is; it follows the tone of each burst, so a Doppler offset of +-10 kHz needs no retuning. Runs on its own thread in async mode.
#pragma once
#include "dect2/common/ring.h"
#include "dect2/kasa/kasa.h"
#include <memory>

namespace kaalapp {

struct KasaView {
    bool on = false;                        // a good packet was heard lately
    dect2::kasa::View v;                    // what was received (stays after the signal is gone)
};

class KasaLane {
public:
    KasaLane();
    ~KasaLane();
    void configure(double inputRateHz);     // starts over on a new input rate; what was received stays
    void clear();                           // forgets what was received too
    void setAsync(bool on);
    void feed(const dect2::cf32* iq, size_t n);
    void flush();                           // waits for what was fed
    KasaView view() const;
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

}  // namespace kaalapp
