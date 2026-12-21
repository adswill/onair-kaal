// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// KAAN-Voice in the app's receiver (kaan/voice.h): speech in a 2.7 kHz channel, the radio tuned as for USB. Only used when the Listen mode is
// KAAN-Voice. The input goes to 48 kHz, into the library's receiver; its sound goes to the speaker and the tap.
#pragma once
#include <complex>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace kaalapp {

struct KvoiceView {
    bool on = false;          // locked now
    float snrDb = -99;        // -99: no signal
    float quality = 0;        // 0 .. 1
    float offsetHz = 0;       // how far the radio is tuned off
    float level = 0;          // sound level 0 .. 1
};

class KvoiceLane {
public:
    KvoiceLane();
    ~KvoiceLane();
    void configure(double inputRateHz);   // starts over
    void setPlay(float volume, bool muted, bool silent, std::function<void(const int16_t*, size_t)> tap);
    void feed(const std::complex<float>* iq, size_t n);
    KvoiceView view() const;
    std::vector<float> takeSound();       // tests: all sound decoded so far (48 kHz), kept only after keepSound(true)
    void keepSound(bool on);
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

}  // namespace kaalapp
