// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// onair-kaal: receiving an audio-band signal (KAAL-HF) from a sound card that is wired to a radio's audio output. The sound is real; the KAAL-HF lane
// (HfLane, inside AutoReceiver) wants complex samples with the signal on the positive side, as a radio tuned to the dial would give them. AudioToIq makes
// them (a Hilbert transform), CardListener runs the capture and the receiver. Nothing here opens a window or plays a sound.
#pragma once
#include <cstdint>
#include "auto_rx.h"
#include <atomic>
#include <complex>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace kaalapp {

// Real audio in, the analytic signal out (only the positive frequencies, about 200 samples late): a USB signal at the dial gives 300 .. 3000 Hz.
class AudioToIq {
public:
    AudioToIq();
    void reset();
    void process(const float* x, size_t n, std::vector<std::complex<float>>& out);
private:
    std::vector<float> h_, hist_;   // the odd taps of the filter, and the last samples
    size_t pos_ = 0;
};

class CardListener {
public:
    CardListener();
    ~CardListener();
    // device: the sound card's AudioIn id, "" the system's input. "file:PATH" reads a WAV file instead (tests, and a recording of a radio's audio).
    // A file is read as fast as the receiver takes it unless realtime. false: err says why in plain words.
    bool start(const std::string& device, bool realtime, std::string& err);
    void stop();
    bool running() const { return running_.load(); }
    bool finished() const { return finished_.load(); }   // the file ended
    // Audio at 48 kHz from anywhere (the capture thread uses it); the receiver hears it.
    void pushAudio(const float* mono, size_t n);
    void flush();                          // waits for what was pushed
    AutoView view() const { return rx_.view(); }
    float peak() const { return peak_.load(); }
    double seconds() const { return (double)fed_.load() / 48000.0; }
private:
    void run(bool file, bool realtime);
    AutoReceiver rx_;
    AudioToIq iq_;
    std::vector<std::complex<float>> buf_;
    std::unique_ptr<struct CardIn> in_;
    std::thread th_;
    std::atomic<bool> running_{false}, finished_{false}, quit_{false};
    std::atomic<float> peak_{0};
    std::atomic<uint64_t> fed_{0};
};

}  // namespace kaalapp
