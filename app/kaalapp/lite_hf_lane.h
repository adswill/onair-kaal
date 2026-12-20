// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// KAAL-Lite "Fading HF" in the app's receiver (dect2/narrow/lite_hf.h), run beside LiteLane on the same samples: one single-sideband channel, the radio tuned as for USB. Each over is a separate
// transmission: the voice is decoded (KAVA, lost frames concealed) and played, the callsign and the text are shown. Runs on its own thread in async mode.
#pragma once
#include <cstdint>
#include "lite_lane.h"   // LiteView
#include <functional>
#include <complex>
#include <memory>
#include <string>
#include <vector>

namespace kaalapp {

class LiteHfLane {
public:
    LiteHfLane();
    ~LiteHfLane();
    void configure(double inputRateHz);
    void clear();
    void setAsync(bool on);
    void setPlay(float volume, bool muted, bool silent, std::function<void(const int16_t*, size_t)> tap);   // 48 kHz mono int16 to the tap
    void feed(const std::complex<float>* iq, size_t n);
    void flush();
    LiteView view() const;
    // tests: the decoded voice at 8 kHz of everything heard (kept only when asked)
    void keepVoice(bool on);
    std::vector<int16_t> takeVoice();
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

}  // namespace kaalapp