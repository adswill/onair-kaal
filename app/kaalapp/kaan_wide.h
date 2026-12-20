// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// onair-kaal: KAAN stereo, an analog stereo signal with sound to 15 kHz. The KAAN library (kaan/stereo.h, LICENSE-KAAN) does the demodulation at its
// own sample rate; this brings the radio's samples there and the sound to 48 kHz.
#pragma once
#include <cstdint>
#include <complex>
#include <cstddef>
#include <memory>
#include <vector>
#include <kaan/stereo.h>

namespace kaalapp {

using KaanWideStatus = kaan::StereoStatus;

class KaanWideDemodulator {
public:
    KaanWideDemodulator();
    ~KaanWideDemodulator();
    bool configure(double inRateHz);   // false: no resampler for this rate, or the rate is too low to hold the signal
    void reset();
    void retuned(double deltaHz);      // the radio was tuned up by this much: the sound goes on
    void setListen(bool on);           // off: looks for the signal and follows it, but makes no sound (cheaper)
    // Appends 48 kHz stereo sound (left, right, ...) to lr.
    void process(const std::complex<float>* iq, size_t n, std::vector<float>& lr);
    KaanWideStatus status() const;
    bool takePacket(std::vector<uint8_t>& packet);   // what the sender put next to the sound (kaan_data.h); false: none waiting
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

}  // namespace kaalapp
