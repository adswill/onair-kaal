// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// KAAL-Lite 2 in the app's receiver (dect2/narrow/lite.h): one single-sideband channel, the radio tuned as for USB. Each over is a separate
// transmission: every frame (160 ms of voice) is decoded the moment it arrives, the KAVA voice goes to the speaker at once (a 20 ms jitter buffer at the
// start of an over, none after), a bad frame is concealed, the callsign and the text are shown. Runs on its own thread in async mode; the radio
// samples are handled in 480-sample (10 ms) pieces.
#pragma once
#include <cstdint>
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
    double lastOk = -1e9;                   // the same, for the last frame that passed its CRC (a lane that locked on another speed's signal never has one)
    double lastHeard = -1e9;                // input seconds fed when it was heard (the lanes of one receiver share the clock): which lane heard last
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
    // tests: the clock the play-at times are read from (seconds, steady); default is the system's steady clock
    void setClock(std::function<double()> clock);
    // called for every frame of voice that is scheduled: playAt = clock time its first sample is due, samples = 48 kHz samples, first = first of an over
    void setPlayHook(std::function<void(double playAt, size_t samples, bool first)> hook);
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
