// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KACW: Morse where one blip carries two bits. Spec: docs/KACW.md.
//   Ear     two pitches, dot or dash on each, so every element is one of four (dd, dD, td, tD...). A code made for letter frequency
//           (E is one short blip) in ordinary Morse timing: a trained ear can copy it.
//   Machine four-tone keyed bursts (4-FSK), a short sync, callsign, CRC, convolutional code and interleaving.
//   Morse   plain on/off Morse, for the same WPM, the same tools and the same measurements.
// All signals are complex baseband at 48 kHz: a tone of f Hz is exp(j 2 pi f t), as an upper-sideband radio tuned to the dial makes it.
// Peak tone amplitude is 1, so "SNR" everywhere is the peak tone power against the noise power in 2.5 kHz.
#pragma once
#include <complex>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace dect2::kacw {

using cf = std::complex<float>;
constexpr double kFs = 48000.0;
constexpr double kMinHz = 300, kMaxHz = 3000;   // where a signal may sit above the dial

// ---- the codes ----
const char* morseOf(char c);                                      // ".-", nullptr: none (letters, digits . , ? / = -)
char fromMorse(const std::string& dotsAndDashes);                 // 0: none
// Ear code: d low dot, D low dash, t high dot, T high dash. Shortest first, in order of how common the letter is in English.
const std::vector<std::pair<char, std::string>>& earTable();
std::string earOf(char c);                                        // "": none
char fromEar(const std::string& pattern);                         // 0: none

// ---- timing: standard Morse (PARIS = 50 units, unit = 1.2 / WPM s); Farnsworth stretches the gaps only ----
struct Keying { double wpm = 20; double farnsworth = 0; };      // farnsworth: the overall WPM wanted (below wpm), 0: off
struct Gaps { double unit, letter, word; };                       // seconds: one unit (inside a letter), between letters, between words
Gaps gaps(const Keying& k);

struct MorseParams { Keying key; double toneHz = 700; };
struct EarParams { Keying key; double lowHz = 600, highHz = 800; };
std::vector<cf> modulateMorse(const std::string& text, const MorseParams& p);
std::vector<cf> modulateEar(const std::string& text, const EarParams& p);
double morseSeconds(const std::string& text, const Keying& k);
double earSeconds(const std::string& text, const Keying& k);

// ---- the receiver for Morse and Ear: tones at known pitches, speed set or found ----
struct KeyedConfig {
    bool ear = false;
    double lowHz = 700, highHz = 800;   // Morse uses lowHz only
    Keying key;
    bool autoSpeed = false;             // find the speed from the dots (key.wpm is the first guess)
};
class KeyedRx {
public:
    explicit KeyedRx(const KeyedConfig& c);
    ~KeyedRx();
    void tune(double lowHz, double highHz);   // another pitch; what was heard stays
    void push(const cf* x, size_t n);
    void flush();                             // the stream ended: close the last letter
    std::string text() const;                 // everything so far ('~' is a blip pattern that is no letter)
    std::string take();                       // what is new since the last take()
    double wpm() const;
    double snrDb() const;                     // of the signal against the noise in 2.5 kHz, 0 while none
    bool signal() const;
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

// Where the strongest steady tones are: a spectrum averaged over the last seconds. Used to find the pitch of a keyed signal.
struct Peak { double hz, db; };   // db above the median of the spectrum
class ToneFinder {
public:
    ToneFinder();
    ~ToneFinder();
    void push(const cf* x, size_t n);
    std::vector<Peak> peaks(int most = 4) const;   // strongest first, at least 40 Hz apart, inside kMinHz..kMaxHz
    void reset();
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

// ---- Machine ----
constexpr int kSyncSymbols = 24;
constexpr int kCallChars = 6;
constexpr int kClassChars[4] = {16, 32, 64, 128};   // the message length classes; the sync word tells which
struct MachineParams {
    double wpm = 20;                // the Morse speed it is measured against
    double symbolsPerUnit = 3;      // symbols per Morse unit (so symbol time = unit / this)
    double baseHz = 900;            // the lowest of the four tones
};
struct MachineTiming {
    int tsP = 0, decim = 0;         // symbol length in samples at fs/decim; decim 6..12
    double symbolSec = 0, spacingHz = 0, baud = 0, widthHz = 0;
};
MachineTiming machineTiming(double wpm, double symbolsPerUnit);
std::vector<uint8_t> machineSymbols(const std::string& callsign, const std::string& text);   // one frame: sync, then the coded message (symbols 0..3)
std::vector<cf> modulateMachine(const std::string& callsign, const std::string& text, const MachineParams& p);   // frames of up to 128 characters each, one after the other
double machineSeconds(const std::string& text, const MachineParams& p);   // for one frame of text (callsign included)

struct MachineFrame { std::string callsign, text; double snrDb = 0, baseHz = 0; };
class MachineRx {
public:
    explicit MachineRx(const MachineParams& p);   // wpm and symbolsPerUnit must match the sender's
    ~MachineRx();
    void push(const cf* x, size_t n);
    std::vector<MachineFrame> take();             // frames whose check passed since the last take()
    int locks() const;                            // how many syncs were found (frames that failed the check too)
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

// ---- text helpers ----
std::string cleanText(const std::string& s);      // upper case, only what the codes can send; other characters become '?'
double occupiedHz(const std::vector<cf>& x, double fraction = 0.99);   // width holding that share of the power
size_t editDistance(const std::string& a, const std::string& b);

}  // namespace dect2::kacw
