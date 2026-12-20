// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// KAAL-Lite push to talk, the sending side as a pure class (docs/KAAL-LITE.md). step(n, mic) takes n samples of the microphone (mono, 48 kHz)
// and gives n samples of signal (48 kHz, complex). Idle: exact zeros. PTT goes down: the over starts AT ONCE (a preamble of about 160 ms that carries
// the first voice frame's wait, then the training symbol); every 160 ms of voice (4 KAVA frames of 40 ms) is encoded and sent as one frame the moment
// it is complete, so the sound is heard about 0.35 s later. PTT released: the part-frame is padded with silence, flagged as the end, then zeros again.
// A typed text goes as a short burst while idle (without the microphone), sent twice. The callsign and the text also go along with the voice,
// one side byte in each frame (a message of up to 60 bytes comes round every 4 to 16 frames).
#pragma once
#include "dect2/narrow/lite.h"
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace kaalapp {

constexpr size_t kLiteMaxText = 47;     // bytes of the text that goes along with the voice (callsign 12 + separator + text = the 60 bytes of a side message)
constexpr size_t kLiteMaxBurst = 200;   // bytes of a typed text burst
constexpr char kLiteSep = '\x1f';       // callsign and text in one message

class LiteTx {
public:
    explicit LiteTx(bool far = true);   // far: K1_2 voice (default), else K2_4 (Clear); throws when the voice codec cannot be made
    ~LiteTx();
    void setPtt(bool on);
    void setCallsign(const std::string& c);   // up to 12 bytes
    void setText(const std::string& t);       // goes along with the voice (up to kLiteMaxText bytes)
    void sendText(const std::string& t);      // one burst, without the microphone, when idle
    std::vector<dect2::narrow::cf> step(size_t n, const float* mic);   // mic may be null (silence). Call it with n = 960 (20 ms) for the lowest delay
    bool inOver() const;                      // the signal is on (an over or a text burst has started and not ended)
    float micLevel() const;                   // peak of the last step, 0 .. 1
    struct Impl;
private:
    void warm();                              // one throwaway over and text burst at construction, so the first key is as quick as the others
    std::unique_ptr<Impl> p_;
};

}  // namespace kaalapp
