// KAAN: KA Analog, the "noise block" analog audio mode, 12 kHz channel.
// Copyright (c) 2026 adswill. All rights reserved. See LICENSE.
//
// A 5.5 kHz audio block (relative to its reference pilot: pilot at 0 Hz, audio 35 .. 5000 Hz, FM gain
// line at 5400 Hz +-100 Hz) is multiplied by a known spreading wave: a constant-amplitude tone whose
// frequency moves at random (a new seeded random value every 128 samples, linear in between) between
// -5150 and -50 Hz of the channel centre, repeating every 8192 samples. The result fills about
// 10.4 kHz of the 12 kHz channel evenly, like noise. One faint plain pilot (103 cycles per spreading
// period, +301.76 Hz) lets a receiver find the channel. A receiver that knows the spreading wave and its
// timing multiplies by its conjugate: the block comes back exactly. Everything else (a carrier, a
// whistle, a neighbour) is spread out by that same step. See docs/SPEC.md.
#pragma once

#include <atomic>
#include <complex>
#include <cstddef>
#include <memory>

namespace kaan {

using cf = std::complex<float>;

// ---- fixed parameters of the mode (the spec) ----
constexpr double kFs = 24000.0;            // modem sample rate (complex baseband and audio)
constexpr double kChannelHz = 12000.0;     // occupied channel, -6 .. +6 kHz
constexpr double kSpreadLowHz = -5150.0;   // spreading wave frequency range (relative to channel centre)
constexpr double kSpreadHighHz = -50.0;
constexpr int kSpreadPeriod = 8192;        // samples; the spreading wave repeats exactly
constexpr int kSpreadKnot = 128;           // a new random frequency every 128 samples (linear in between)
constexpr int kPlainPilotCycles = 103;     // faint unspread pilot, for finding the channel: 103 cycles per
constexpr double kPlainPilotHz = kFs * kPlainPilotCycles / kSpreadPeriod;  // period = 301.76 Hz (receiver knows its phase)
constexpr float kPlainPilotAmp = 0.04f;
constexpr double kGainLineSpacingHz = 5400.0;  // gain line centre = pilot + 5400 Hz
constexpr double kAudioLowHz = 35.0;       // audio band, above the pilot
constexpr double kAudioHighHz = 5000.0;
constexpr float kAnchorAmp = 0.06f;        // pilot amplitudes (compressed audio is 0.2 RMS at threshold)
constexpr float kGainLineAmp = 0.06f;
constexpr double kGainMinDb = -12.0;       // compressor gain range carried by the gain line
constexpr double kGainMaxDb = 36.0;
constexpr double kGainCentreDb = 12.0;     // gain sent at the gain line's centre frequency
constexpr double kHzPerDb = 100.0 / 24;    // gain line deviation: -12 dB -> -100 Hz, +36 dB -> +100 Hz
constexpr double kPreTau1 = 75e-6;         // pre-emphasis shelf (75 us zero, 15 us pole)
constexpr double kPreTau2 = 15e-6;

// The spreading wave at sample t (any real t; it repeats every kSpreadPeriod samples):
// its phase in radians (mod 2 pi) and its frequency in Hz.
double spreadPhase(double t);
double spreadHz(double t);

struct ModulatorConfig {
    double ratio = 3.0;          // compression ratio (output level change = input change / ratio)
    double thresholdDb = -14.0;  // input RMS level (dBFS, after pre-emphasis) that is sent with 0 dB gain
    double attackMs = 2.0;       // level detector
    double releaseMs = 120.0;
    double gainSmoothHz = 20.0;  // two one-pole smoothers on the gain (dB) -> keeps the gain line narrow
    bool preEmphasis = true;
    float envelopeCeiling = 0.6f;  // > 0: clip the envelope here (band-limited residue), lowers PAPR
};

class Modulator {
public:
    explicit Modulator(const ModulatorConfig& cfg = ModulatorConfig());
    ~Modulator();
    // audio: mono, 24 kHz, full scale +-1.  out: complex baseband, 24 kHz, centred on the channel.
    void process(const float* audio, size_t n, cf* out);
    void process(const float* left, const float* right, size_t n, cf* out);  // sent as (L+R)/2
    static int latency();  // audio input -> its place in the output block, samples
    double lastGainDb() const;
    size_t clippedSamples() const;
    void reset();

private:
    struct Impl;
    std::unique_ptr<Impl> d;
};

struct DemodStatus {
    bool locked = false;      // despreading (timing found)
    double offsetHz = 0;      // tuning error being corrected
    double snrDb = -99;       // estimated signal-to-noise ratio of the whole signal in 10 kHz
    double gainDb = 0;        // compressor gain being undone right now
    int removedLines = 0;     // steady carriers/whistles being removed
};

class Demodulator {
public:
    Demodulator();
    ~Demodulator();
    // in: complex baseband at 24 kHz, channel centred within +-1.5 kHz. Silent until the timing is found.
    void process(const cf* in, size_t n, float* audio);
    void process(const cf* in, size_t n, float* left, float* right);  // same audio on both
    DemodStatus status() const;
    void reset();
    void setExpander(bool on);       // off = listen to the compressed audio (A/B)
    void setLineRemover(bool on);    // off = keep steady carriers/whistles (A/B)
    static int latency();            // receiver audio latency, samples

private:
    struct Impl;
    std::unique_ptr<Impl> d;
};

}  // namespace kaan
