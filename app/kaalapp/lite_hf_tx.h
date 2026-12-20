// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// KAAL-Lite "Fading HF" speed, the sending side (the 2.16 s-block modem, dect2::narrow::lite_hf; about 2.7 s delay). The low-delay sender is LiteTx. step(n, mic) takes n samples of the microphone (mono, 48 kHz)
// and gives n samples of signal (48 kHz, complex). Idle: exact zeros. PTT held: the over starts (preamble), the voice goes out in blocks of 54 frames
// (3 Supers of 18, 2.16 s), so the sound is heard about 2.5 s later. PTT released: the last block is padded with silence frames and ends the over, then zeros again.
// A typed text goes as a short burst while idle (without the microphone). The callsign and the text also go along with the voice, 7 bytes in each Super.
#pragma once
#include "dect2/narrow/lite_hf.h"
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace kaalapp {

constexpr size_t kLiteHfMaxText = 200;   // bytes of the typed text

class LiteHfTx {
public:
    explicit LiteHfTx();   // Far voice (K1_2) with the long interleaver; throws when the voice codec cannot be made
    ~LiteHfTx();
    void setPtt(bool on);
    void setCallsign(const std::string& c);   // up to 12 bytes
    void setText(const std::string& t);       // goes along with the voice (up to kLiteHfMaxText bytes)
    void sendText(const std::string& t);      // one burst, without the microphone, when idle
    std::vector<dect2::narrow::cf> step(size_t n, const float* mic);   // mic may be null (silence)
    bool inOver() const;                      // the signal is on (an over or a text burst has started and not ended)
    float micLevel() const;                   // peak of the last step, 0 .. 1
    struct Impl;
private:
    std::unique_ptr<Impl> p_;
};

}  // namespace kaalapp