// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KA-NARROW Lite profile: the modem of KAAL-Lite (docs/KAAL-LITE.md). Voice, a station name and a short text in ONE single-sideband channel,
// audio 300 to 2700 Hz, centred on 1500 Hz, 48 kHz complex air rate (the real part is the audio an SSB rig takes; the complex signal is the USB channel
// with its lower edge at the dial).
//
// OFDM at an internal 6 kHz (the air signal is filtered up by 8): 120-sample symbols (50 Hz carrier spacing), a 15-sample cyclic prefix (2.5 ms), 48
// carriers (300 .. 2650 Hz), every 4th one a pilot (12 pilots, 36 data carriers, QPSK). 135 samples = 22.5 ms per symbol.
// One superframe = 32 symbols = 0.72 s = one LDPC codeword (kaalm::LdpcLong(19, 96): n 2304, k 1824, rate 19/24), coded bits interleaved over the
// whole superframe. That is 18 voice frames of 40 ms (K2_4: 12 bytes each = 216 bytes) plus 12 bytes: info = [flags][seq][side index][7 side
// bytes][216 area bytes][CRC-16], 228 bytes, whitened.
// An over starts with a preamble (14 repeats of a 30-sample sequence, 70 ms: timing and carrier offset up to +-100 Hz), one training symbol (all carriers
// known), then superframes back to back; the last one has the end flag. Idle = no samples at all.
// Receiver: finds the preamble (Schmidl-Cox at lag 30 and 120), times the training symbol, then per symbol a DFT of the 48 carriers, a least squares
// channel model (8 taps, 2 samples apart, from the 12 pilots) smoothed over +-2 symbols, soft QPSK, LDPC, CRC. It follows a carrier offset and the
// sample clock, and gives up after 4 bad superframes in a row.
#pragma once
#include "dect2/narrow/narrow.h"
#include <cstdint>
#include <memory>
#include <vector>

namespace dect2::narrow::lite {

constexpr int kVoiceBytes = 12, kVoiceFrames = 18, kAreaBytes = 216, kSideBytes = 7, kInfoBytes = 228;
constexpr int kSuperSamples = 34560;       // 48 kHz samples of one superframe (0.72 s)
constexpr double kSuperSeconds = 0.72;
constexpr double kCentreHz = 1500, kLoHz = 300, kHiHz = 2700;

struct Super {
    bool voice = true;                      // true: the area holds 18 voice frames; false: it holds side data (a text burst)
    bool end = false;                       // the last superframe of an over
    uint8_t msgId = 0;                      // 0 .. 63: which side message the chunks belong to
    uint8_t seq = 0;                        // counts superframes, modulo 256
    uint8_t sideIdx = 0;                    // side chunk number; bit 7: the last chunk
    uint8_t side[kSideBytes] = {};
    std::vector<uint8_t> area;              // kAreaBytes (shorter is padded with zeros)
};
std::vector<uint8_t> packSuper(const Super& s);                 // kInfoBytes, CRC included
bool unpackSuper(const std::vector<uint8_t>& info, Super& s);   // false when the CRC fails

// Transmitter: start() once per over, super() for each superframe, finish() after the last one.
class Modulator {
public:
    Modulator();
    ~Modulator();
    std::vector<cf> start();                // preamble + training symbol
    std::vector<cf> super(const Super& s);  // exactly kSuperSamples samples
    std::vector<cf> finish();               // the tail of the filter (zeros after it)
    struct Impl;
private:
    std::unique_ptr<Impl> p_;
};

struct Event {
    enum Kind { Start, Frame, End, Lost } kind = Frame;
    bool ok = false;                        // Frame: CRC passed
    Super s;                                // Frame, ok
    float snrDb = 0;                        // signal over noise in 2500 Hz, from the pilots
    double offsetHz = 0;                    // carrier offset being followed
    int ldpcIterations = 0;
};

// push() any block size of 48 kHz complex samples; take() the events.
class Receiver {
public:
    Receiver();
    ~Receiver();
    void push(const cf* x, size_t n);
    std::vector<Event> take();
    bool locked() const;                    // inside an over
    struct Impl;
private:
    std::unique_ptr<Impl> p_;
};

}  // namespace dect2::narrow::lite
