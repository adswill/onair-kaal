// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// KA-NARROW Lite 2: the modem of KAAL-Lite, built for push to talk with almost no delay. Voice, a callsign and a short text in ONE single-sideband
// channel, audio 300 to 2700 Hz, centred on 1500 Hz, 48 kHz complex air rate (the real part is the audio an SSB rig takes).
//
// OFDM at an internal 6 kHz (the air signal is filtered up by 8): 90-sample FFT (66.7 Hz spacing), 25-sample cyclic prefix (4.2 ms), symbol 115 samples =
// 19.17 ms, 37 carriers (300 .. 2700 Hz), QPSK. Scattered pilots in EVERY symbol: every 6th carrier, the pattern moves by 2 carriers each symbol, so 3 symbols
// sample every 2nd carrier (51 pilots of 296 carrier slots in a frame).
// One frame = 8 symbols = 4 KAVA voice frames (160 ms) = 490 coded bits, ALL interleaved over the frame (every carrier and symbol): a frame is decoded
// the moment its last symbol has arrived, nothing waits for later frames. Two speeds (the training symbol says which): Far (K1_2 voice, 4 x 6 bytes):
// info = [flags/seq][side][24 voice bytes][CRC-16] = 224 bits, rate 0.46; Clear (K2_4, 4 x 12 bytes): 416 bits, rate 0.85. Info bits are whitened. The code
// is a tail-biting convolutional code, K 7, rate 1/3 (Far) or 1/2 (Clear), punctured evenly, soft Viterbi around the circle (it matched a short LDPC code in
// measurements and is far cheaper).
// An over starts with a preamble (15 repeats of a 24-sample sequence, 60 ms: timing and carrier offset up to +-100 Hz) and one training symbol
// (all carriers known; its pattern is the speed), sent the moment the key goes down; the first frame follows. Every 6th frame a sync pair (a periodic
// symbol + the training symbol, 38 ms) comes before it, so a receiver that joins late, or lost the signal in a fade, locks again within a second. 6 frames
// plus the pair (periodic symbol of 125 samples + training, 1920 samples at 48 kHz) take exactly 960 ms = the 24 voice frames inside, so a sender that is 1600 samples (33 ms) behind its voice at the start never starves and the air has no gaps. The last frame has the end flag.
// Receiver: finds the preamble (Schmidl-Cox at lag 24, a long and a short window), times the training symbol, then per symbol a DFT of the 37 carriers.
// The channel at each symbol is a 2-D Wiener estimate (delays 12.5 +- 15 samples in frequency, Doppler up to 2 Hz in time) from the pilots of the 4 symbols
// before and after it, and of the frame before (or the training symbol). The noise power is tracked in absolute terms: from the training symbols, and from
// every frame that passes its CRC (the sent symbols are then known); a lost frame can only raise it. Window timing follows the average power-delay profile
// (not the strongest path of the moment, which in a fade jumps between the paths), the carrier offset the pilot phase turn. Soft QPSK, FEC, CRC; a frame
// that fails is the caller's to conceal. The receiver gives up after kBadLimit bad frames in a row.
#pragma once
#include "dect2/narrow/narrow.h"
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace dect2::narrow::lite {

constexpr int kFrameSymbols = 8, kSymbolSamples48 = 920;                // one OFDM symbol = 115 samples at 6 kHz = 920 at 48 kHz
constexpr int kFrameSamples = kFrameSymbols * kSymbolSamples48;         // 7360 samples of 48 kHz = 153.3 ms ... plus the sync pair every 6th frame
constexpr int kFramesPerSync = 6;                                       // a sync pair before every 6th frame (not before the first: the over's preamble is that)
constexpr int kVoicePerFrame = 4;                                       // KAVA frames (40 ms) in one frame
constexpr int kFarBytes = 6, kClearBytes = 12;                          // per KAVA frame
constexpr int kFarData = kVoicePerFrame * kFarBytes, kClearData = kVoicePerFrame * kClearBytes;   // 24 / 48 bytes in a frame
constexpr int kPreambleSamples48 = 2880, kTrainSamples48 = kSymbolSamples48;   // 60 ms, 19.2 ms
constexpr double kCentreHz = 1500, kLoHz = 300, kHiHz = 2700;
constexpr int kBadLimit = 10;                                           // bad frames in a row before the receiver says Lost

struct Frame {
    bool voice = true;                      // true: data = 4 KAVA frames; false: data = bytes of a text burst
    bool end = false;                       // the last frame of an over
    bool far = false;                       // set by the receiver: the over was sent Far (K1_2), else Clear (K2_4)
    uint8_t seq = 0;                        // frame counter, modulo 64
    uint8_t side = 0;                       // one side byte (see SideCarousel)
    std::vector<uint8_t> data;              // kFarData / kClearData bytes (shorter is padded with zeros)
};
std::vector<uint8_t> packFrame(const Frame& f);                         // 28 (Far) or 52 (Clear) bytes, CRC included
bool unpackFrame(const std::vector<uint8_t>& info, Frame& f);           // false when the CRC fails

// A message (callsign + text, up to 60 bytes) carried one byte per frame: seq (6 bits) = page (2 bits) + position (4 bits). Position 0 of a page is a
// header [msgId 4 bits][last page 2 bits], positions 1..15 are 15 message bytes. A page that is not used repeats the earlier ones.
uint8_t sideByte(const std::string& msg, uint8_t msgId, uint8_t seq);
class SideReader {
public:
    // feed the seq and side byte of every frame that passed its CRC; true when a whole message has just been completed
    bool push(uint8_t seq, uint8_t side);
    const std::string& message() const { return msg_; }
    int msgId() const { return id_; }
    void reset();
private:
    int id_ = -1, last_ = 0;
    bool done_ = false;
    uint16_t mask_[4] = {0, 0, 0, 0};
    uint8_t page_[4][15] = {};
    std::string msg_;
};

// Transmitter: start(far) once per over (preamble + training symbol: give these samples to the radio at once), frame() for each frame as soon as its
// 4 voice frames are encoded, finish() after the last one. frame() returns 8 symbols (7360 samples); before every 6th frame also the sync pair (+1920).
class Modulator {
public:
    Modulator();
    ~Modulator();
    // reps: repeats of the 24-sample preamble sequence (at least 15 = 60 ms; more only lengthens the carrier before the training symbol: a sender that
    // keys at once but whose first frame is not ready yet fills the time with them). 920 samples for the training symbol come after the repeats.
    std::vector<cf> start(bool far, int reps = 15);
    std::vector<cf> frame(const Frame& f);
    std::vector<cf> finish();                   // the tail of the filter
    struct Impl;
private:
    std::unique_ptr<Impl> p_;
};

struct Event {
    enum Kind { Start, Frame, End, Lost } kind = Frame;
    bool ok = false;                        // Frame: CRC passed
    bool far = true;                        // the speed of the over
    lite::Frame f;                          // Frame, ok
    uint64_t sample = 0;                    // Frame/Start: input samples (48 kHz) received when it was reported
    float snrDb = 0;                        // signal over noise in 2500 Hz, from the pilots
    double offsetHz = 0;                    // carrier offset being followed
};

// push() any block size of 48 kHz complex samples; take() the events. A Frame event (ok or not) comes for every frame slot of a locked over.
class Receiver {
public:
    Receiver();
    ~Receiver();
    void push(const cf* x, size_t n);
    std::vector<Event> take();
    bool locked() const;                    // inside an over
    static void warm();                     // builds the channel-estimate matrices every receiver shares (otherwise the first frames of the process make them)
    struct Impl;
private:
    std::unique_ptr<Impl> p_;
};

}  // namespace dect2::narrow::lite
