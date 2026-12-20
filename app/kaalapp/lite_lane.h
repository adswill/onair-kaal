// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KAAL-Lite in the app's receiver (dect2/narrow/lite.h): one single-sideband channel, the radio tuned as for USB. Each over is a separate
// transmission: the voice is decoded (KAVA, lost frames concealed) and played, the callsign and the text are shown. Runs on its own thread in async mode.
#pragma once
#include <functional>
#include <complex>
#include <memory>
#include <string>
#include <vector>

namespace kaalapp {

struct LiteView {
    bool on = false;                        // an over was heard lately
    bool receiving = false;                 // inside an over right now
    std::string speed;                      // "Far" / "Clear"
    float snrDb = 0;
    float level = 0;                        // voice level 0 .. 1
    std::string callsign, text;             // of the newest message
    std::vector<std::string> texts;         // newest first, at most 5
    int overs = 0;                          // overs heard since the last clear()
};

class LiteLane {
public:
    LiteLane();
    ~LiteLane();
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
