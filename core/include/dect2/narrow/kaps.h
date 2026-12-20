// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KAPS (KA Position): a position beacon on the KA-NARROW modem (docs/KAPS.md). No relaying: a beacon is heard directly or not at all.
//   pack() / unpack(): the compact bit-packed beacon (callsign + position in 100 bits, then optional motion, telemetry and status text).
//   modulate(): a beacon as a KA-NARROW burst (Ultra or Balanced).
//   Bank: a receiver for every KAPS channel (4 kHz apart, -5 .. +5 around the dial), 48 kHz complex in.
//   Book: the stations heard, newest data per callsign.
#pragma once
#include "dect2/narrow/narrow.h"
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace dect2::kaps {

constexpr int kVersion = 1;
constexpr int kCallMax = 8;                 // characters of a callsign: A-Z 0-9 - /
constexpr int kStatusMax = 60;              // characters of the status text (printable ASCII)
constexpr int kIcons = 64;
constexpr double kChannelHz = 4000;         // channels sit on a raster of this many Hz around the dial
constexpr int kChannelMax = 5;              // channel -5 .. +5

struct Beacon {
    std::string call;                       // 1 .. 8 characters; upper case
    double lat = 0, lon = 0;                // degrees, north and east positive (kept to about 5 m)
    int icon = 0;                           // 0 .. 63
    bool hasMotion = false;
    double altM = 0;                        // -400 .. 65000 m, steps of 8 m
    int speedKmh = 0;                       // 0 .. 511
    int headingDeg = 0;                     // 0 .. 359
    bool hasTelemetry = false;
    int batteryPct = 0;                     // 0 .. 100
    double tempC = 0;                       // -60 .. +67.5, steps of 0.5
    int user[3] = {0, 0, 0};                // 0 .. 255, whatever the sender likes
    std::string status;                     // up to 60 printable characters ("" none)
};

bool validCall(const std::string& c);      // 1 .. 8 characters from A-Z 0-9 - /, upper case
std::string cleanStatus(const std::string& s);   // printable ASCII only, cut to 60
// A beacon as bytes; empty when the callsign is not valid. A beacon is unpacked as it was packed, after the rounding the format says.
std::vector<uint8_t> pack(const Beacon& b);
bool unpack(const std::vector<uint8_t>& bytes, Beacon& out);
int packedBits(const Beacon& b);            // bits before the padding to whole bytes

double distanceKm(double lat1, double lon1, double lat2, double lon2);
double bearingDeg(double lat1, double lon1, double lat2, double lon2);   // from point 1 to point 2, 0 north

// One burst (48 kHz complex, centred on 0 Hz) of the beacon in the profile (Ultra or Balanced), moved to a channel (-5 .. +5).
std::vector<narrow::cf> modulate(narrow::Profile p, const Beacon& b, int channel = 0);
double channelOffsetHz(int channel);

struct Heard {
    Beacon beacon;
    narrow::Profile profile = narrow::Profile::Balanced;
    int channel = 0;
    float snrDb = 0;                        // signal over noise in 2500 Hz
    double offsetHz = 0;                    // the carrier's distance from its channel
    double timeSec = 0;                     // seconds since the bank started, where the burst began
};

class Bank {
public:
    Bank();
    ~Bank();
    void push(const narrow::cf* x, size_t n);   // 48 kHz complex, any block size
    // Only whole, CRC-checked, well-formed beacons. A beacon heard on several channels at once (a strong one spills onto its neighbours) comes out
    // once, from the channel with the best SNR; it is held back half a second of input for that, unless flush is true (the end of a recording).
    std::vector<Heard> take(bool flush = false);
    void setChannels(int lo, int hi);           // listen on these channels only (default all: -5 .. +5)
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

struct Station {
    Beacon beacon;
    narrow::Profile profile = narrow::Profile::Balanced;
    int channel = 0;
    float snrDb = 0;
    double firstSec = 0, lastSec = 0;       // when it was first and last heard (the caller's clock)
    int count = 0;                          // beacons heard
};

class Book {
public:
    void add(const Heard& h, double nowSec);
    std::vector<Station> list() const;      // newest first
    void clear() { m_.clear(); }
    size_t size() const { return m_.size(); }
private:
    std::map<std::string, Station> m_;
};

}  // namespace dect2::kaps
