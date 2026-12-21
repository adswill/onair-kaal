// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// KAVL video in the app's receiver (KavlRx): only used when the Listen mode is KAVL. The IQ goes to a worker thread (KavlRx::push waits while
// the decoder is behind, which the radio thread must never do); the same thread keeps the newest picture and plays the sound.
#pragma once
#include <complex>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace kaalapp {

struct KavlView {
    bool on = false;                    // pictures are arriving
    int w = 0, h = 0;
    std::shared_ptr<const std::vector<uint8_t>> nv12;   // w * h * 3 / 2: the newest picture (shared: a view is cheap to copy; the GPU converts it)
    int pictureRev = 0;                 // changes with every new picture
    std::string station, callsign, profile;
    std::string sound;                  // the sound codec of the signal in plain words, e.g. "KAVA 16 kbit/s stereo" (empty until the profile is known)
    long lost = 0, frames = 0;
    double snrDb = 0;
    long shown = 0, skipped = 0;        // pictures put on the screen / skipped for being late
    double soundMs = 0, soundGapMs = 0, soundLagMs = 0;  // KAVA sound put out / the silence in it while playing
    double delaySec = -1;               // from the transmitter's encoder to the screen (clock packets); -1 = not known
    std::string audioError;
    int kahyLevel = -1;                 // KAHY-TV: the picture level shown, 0 basic .. 3 best (-1: not KAHY-TV)
};

class KavlLane {
public:
    KavlLane();
    ~KavlLane();
    void configure(double inputRateHz);   // starts over (the receiver finds the profile again)
    void clear();
    void setPlay(float volume, bool muted, bool silent);
    void feed(const std::complex<float>* iq, size_t n);   // never waits
    void flush();                         // waits until what was fed is decoded (tests)
    KavlView view() const;
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

}  // namespace kaalapp
