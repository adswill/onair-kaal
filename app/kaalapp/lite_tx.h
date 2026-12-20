// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KAAL-Lite push to talk, the sending side as a pure class (docs/KAAL-LITE.md). step(n, mic) takes n samples of the microphone (mono, 48 kHz)
// and gives n samples of signal (48 kHz, complex). Idle: exact zeros. PTT held: the over starts (preamble), the voice goes out in blocks of 54 frames
// (3 Supers of 18, 2.16 s), so the sound is heard about 2.5 s later. PTT released: the last block is padded with silence frames and ends the over, then zeros again.
// A typed text goes as a short burst while idle (without the microphone). The callsign and the text also go along with the voice, 7 bytes in each Super.
#pragma once
#include "dect2/narrow/lite.h"
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace kaalapp {

constexpr size_t kLiteMaxText = 200;   // bytes of the typed text
constexpr char kLiteSep = '\x1f';      // callsign and text in one message

class LiteTx {
public:
    explicit LiteTx(bool far = true);   // far: K1_2 voice (default), else K2_4 (Clear); throws when the voice codec cannot be made
    ~LiteTx();
    void setPtt(bool on);
    void setCallsign(const std::string& c);   // up to 12 bytes
    void setText(const std::string& t);       // goes along with the voice (up to kLiteMaxText bytes)
    void sendText(const std::string& t);      // one burst, without the microphone, when idle
    std::vector<dect2::narrow::cf> step(size_t n, const float* mic);   // mic may be null (silence)
    bool inOver() const;                      // the signal is on (an over or a text burst has started and not ended)
    float micLevel() const;                   // peak of the last step, 0 .. 1
    struct Impl;
private:
    std::unique_ptr<Impl> p_;
};

}  // namespace kaalapp
