// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// KAAN-AM stereo in the app's receiver (kaan/amst_stream.h): an AM signal any AM radio plays in mono, here in stereo. The carrier is where the radio
// is tuned. Only used when the Listen mode is KAAN-AM stereo. The input goes to 48 kHz, into the library's receiver; its sound goes to the speaker and the tap.
#pragma once
#include <complex>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace kaalapp {

constexpr int kKaanAmWidths[] = {9, 10, 12, 16, 20};   // channel widths in kHz
inline int kaanAmWidth(int kHz) { for (int w : kKaanAmWidths) if (w == kHz) return w; return 9; }   // anything else: the default

struct KaanAmView {
    bool on = false;          // locked now
    bool stereo = false;      // the signal carries stereo
    float snrDb = -99;        // -99: no signal
    float level = 0;          // sound level 0 .. 1
};

class KaanAmLane {
public:
    KaanAmLane();
    ~KaanAmLane();
    void configure(double inputRateHz);   // starts over
    void setWidth(int kHz);               // starts over when it changes
    void setPlay(float volume, bool muted, bool silent, std::function<void(const int16_t*, size_t)> tap);   // tap: mono
    void feed(const std::complex<float>* iq, size_t n);
    KaanAmView view() const;
    std::vector<float> takeSound();       // tests: all sound decoded so far (48 kHz, left and right in turn), kept only after keepSound(true)
    void keepSound(bool on);
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

}  // namespace kaalapp
