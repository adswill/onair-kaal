// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// KAHY-TV receive for the app (library kaan/kahy.h): IQ in (any rate from 512 kS/s up) -> pictures of the best level that decodes + KAVA sound.
// The view is the KAVL one, so the same screen draws it. Own worker thread; feed() never waits. Pictures and sound wait kStartupSec so that
// every level has arrived, then play at the sender's clock.
#pragma once
#include "kavl_lane.h"

namespace kaalapp {

class KahyLane {
public:
    KahyLane();
    ~KahyLane();
    void configure(double inputRateHz);   // starts over
    void clear();
    void setPlay(float volume, bool muted, bool silent);
    void feed(const std::complex<float>* iq, size_t n);   // never waits
    void flush();                         // waits until what was fed is decoded (tests)
    KavlView view() const;
    void setRealTime(bool on);            // false (tests): pictures are shown as soon as they are decoded
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

}  // namespace kaalapp
