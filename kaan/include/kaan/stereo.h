// KAAN stereo: an analog stereo signal, sound to 15 kHz, 38 kHz wide.
// Copyright (c) 2026 adswill. All rights reserved. See LICENSE-KAAN.
#pragma once
#include <complex>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace kaan {

constexpr double kStereoFs = 51200;         // the demodulator's sample rate, signal and sound
constexpr double kStereoChannelHz = 37850;  // occupied channel

struct StereoStatus {
    bool locked = false;
    double offsetHz = 0;    // where the signal's middle is, from the tuned frequency
    double snrDb = 0;
    double moving = 0;      // 0 a steady signal, 1 a fading one
    double delayMs = 0, clockPpm = 0;
    uint64_t packets = 0;   // data packets received whole
};

class StereoDemodulator {
public:
    // A Fourier transform in place on split samples, 2^log2n of them; the inverse is not scaled.
    using Fft = void (*)(float* re, float* im, int log2n, bool inverse);
    explicit StereoDemodulator(Fft fft);
    ~StereoDemodulator();
    void reset();
    void setListen(bool on);            // off: finds the signal and follows it, without sound (cheaper)
    // The caller moves its input down by centreHz() before it filters it to kStereoFs. The value changes when a signal is found off to one side.
    double centreHz() const;
    // The radio was tuned up by deltaHz; inRateHz is the width the caller can reach. false: out of reach, everything starts again.
    bool retuned(double deltaHz, double inRateHz);
    void process(const std::complex<float>* in, size_t n);
    size_t ready() const;               // sound samples waiting (real part left, imaginary part right)
    const std::complex<float>* sound() const;
    void clearSound();
    StereoStatus status() const;
    // the data the sender put in (StereoModulator::sendPacket), whole packets only, oldest first; false: none waiting
    bool takePacket(std::vector<uint8_t>& packet);
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

// The sender: stereo sound in at kStereoFs, the signal out at kStereoFs as complex baseband centred on the channel, RMS about kStereoTxLevel times 2.
// Works in pieces of 0.64 s: process() hands over whatever is finished. The signal follows the sound by latencySeconds(); the receiver
// undoes that delay.
constexpr float kStereoTxLevel = 0.05f;
class StereoModulator {
public:
    explicit StereoModulator(StereoDemodulator::Fft fft);
    ~StereoModulator();
    void reset();
    void process(const float* lr, size_t frames, std::vector<std::complex<float>>& out);   // lr: frames left/right pairs in [-1, 1]; appends to out
    // Data next to the sound: packets of up to 255 bytes, sent in order at about 48 bytes a second (with none waiting, empty ones keep the
    // channel going). false: too long, or 64 are waiting already. Any thread.
    bool sendPacket(const uint8_t* p, size_t n);
    size_t packetsWaiting() const;
    static double latencySeconds();
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};
// A signal for tests: steady tones on the left (side 0) and the right (side 1), all scaled by loud(seconds). Slow.
struct StereoTone { int side; double hz, level; };
void stereoTestSignal(const StereoTone* tones, int count, double (*loud)(double), double rateHz, double clockPpm, std::complex<float>* out, size_t n);

}  // namespace kaan
