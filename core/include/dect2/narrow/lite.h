// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KA-NARROW Lite profile: the modem of KAAL-Lite (docs/KAAL-LITE.md). Voice, a station name and a short text in ONE single-sideband channel,
// audio 300 to 2700 Hz, centred on 1500 Hz, 48 kHz complex air rate (the real part is the audio an SSB rig takes; the complex signal is the USB channel
// with its lower edge at the dial).
//
// OFDM at an internal 6 kHz (the air signal is filtered up by 8): 120-sample symbols (50 Hz carrier spacing), a 15-sample cyclic prefix (2.5 ms), 48
// carriers (300 .. 2650 Hz), QPSK. Pilots on every 8th carrier (6 per symbol, 42 data carriers); the pilot carriers move by half a spacing every 2nd
// symbol, so two symbols sample the channel every 4th carrier. 135 samples = 22.5 ms per symbol.
// One block = 96 symbols = 3 superframes = 2.16 s, the span of the interleaver (a random permutation of all 8064 coded bits over every carrier and symbol).
// A block holds ONE LDPC word and 3 Supers. Two speeds, found by the receiver by trying both codes: Far (K1_2 voice, 18 frames of 6 bytes per Super, a
// Super is 120 bytes): kaalm::LdpcLong(9, 336), k 3024 shortened to 2880, rate 0.357; Clear (K2_4 voice, 18 frames of 12 bytes, 228 bytes): LdpcLong(17, 336),
// k 5712 shortened to 5472, rate 0.68. The shortening bits are known zeros that are not sent; the first coded bits are sent twice instead.
// Every 2nd block is preceded by a preamble + training symbol (a late joiner locks on it). Each Super is: info = [flags][seq][side index][7 side
// bytes][area bytes][CRC-16], whitened.
// An over starts with a preamble (14 repeats of a 30-sample sequence, 70 ms: timing and carrier offset up to +-100 Hz), one training symbol (all carriers
// known), then superframes back to back; the last one has the end flag. Idle = no samples at all.
// Receiver: finds the preamble (Schmidl-Cox at lag 30 and 120), times the training symbol, then per symbol a DFT of the 48 carriers, a least squares
// channel model (14 taps, 2 samples apart, from the 6 pilots of a symbol, regularised) smoothed over +-10 symbols, soft QPSK, LDPC, CRC. It follows a carrier offset and the
// sample clock, and gives up after 4 bad superframes in a row.
#pragma once
#include "dect2/narrow/narrow.h"
#include <cstdint>
#include <memory>
#include <vector>

namespace dect2::narrow::lite {

constexpr int kVoiceBytes = 12, kVoiceFrames = 18, kAreaBytes = 216, kSideBytes = 7, kInfoBytes = 228;
constexpr int kFarAreaBytes = 108, kFarInfoBytes = 120;   // Far: 18 K1_2 frames of 6 bytes per Super
constexpr int kSuperSamples = 34560;
constexpr int kSupersPerBlock = 3;
constexpr int kBlockSamples = kSupersPerBlock * kSuperSamples;   // 48 kHz samples of one block (2.16 s)
constexpr double kSuperSeconds = 0.72;
constexpr double kCentreHz = 1500, kLoHz = 300, kHiHz = 2700;

struct Super {
    bool voice = true;                      // true: the area holds 18 voice frames; false: it holds side data (a text burst)
    bool end = false;                       // the last superframe of an over
    bool far = false;                       // set by the receiver: the block was sent in the Far speed (K1_2 voice), else Clear (K2_4)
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
    // One block = 3 Supers (kBlockSamples samples, plus a sync burst before every 2nd block); every Super has the same `far` flag, which picks the speed
    // (Far: area = 18 K1_2 frames of 6 bytes, kFarAreaBytes; Clear: 18 K2_4 frames of 12 bytes, kAreaBytes). Anything but 3 Supers gives nothing.
    std::vector<cf> block(const std::vector<Super>& s);
    std::vector<cf> finish();               // the tail of the filter (zeros after it)
    struct Impl;
private:
    std::unique_ptr<Impl> p_;
};

struct Event {
    enum Kind { Start, Frame, End, Lost } kind = Frame;
    bool ok = false;                        // Frame: CRC passed
    bool far = true;                        // Frame: the speed of the block (also for a lost one: the last speed seen)
    int half = 0;                           // Frame: which Super of the block (0 .. 2)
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
