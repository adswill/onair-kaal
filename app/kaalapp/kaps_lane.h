// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// KAPS in the app's receiver: position beacons (dect2/narrow/kaps.h) on 11 channels 4 kHz apart around the dial. The input is brought to 48 kHz, the
// bank listens on every channel, and the stations heard are kept in a book with the track of each one that moves. Own thread in async mode.
#pragma once
#include <cstdint>
#include "dect2/common/ring.h"
#include "dect2/narrow/kaps.h"
#include <memory>
#include <utility>
#include <vector>

namespace kaalapp {

struct KapsRow {
    dect2::kaps::Station st;                           // the newest beacon of the callsign
    std::vector<std::pair<double, double>> track;      // latitude, longitude of the beacons heard, oldest first (at most kTrackMax, only where it moved)
    bool moving() const { return track.size() >= 2 || (st.beacon.hasMotion && st.beacon.speedKmh > 0); }
};
constexpr size_t kKapsTrackMax = 60;

struct KapsView {
    double nowSec = 0;                                  // the receiver's clock: age of a row is nowSec - row.st.lastSec
    std::shared_ptr<const std::vector<KapsRow>> rows;   // newest first; null: nothing heard yet
    uint64_t seq = 0;                                   // grows with every beacon heard
    size_t count() const { return rows ? rows->size() : 0; }
};

class KapsLane {
public:
    KapsLane();
    ~KapsLane();
    void configure(double inputRateHz);     // starts the bank over; the stations heard stay
    void clear();                           // forgets the stations too
    void setAsync(bool on);
    void feed(const dect2::cf32* iq, size_t n);
    void flush();                           // waits for what was fed
    KapsView view() const;
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

}  // namespace kaalapp
