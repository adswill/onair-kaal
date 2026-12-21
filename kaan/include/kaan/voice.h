// KAAN-Voice: 2.7 kHz (300-2700 Hz) analogue voice mode for SSB, streaming C++ library.
// Private. Tx: push 48 kHz mono PCM, pull a 48 kHz real audio signal for an SSB transmitter's audio input
// (or a complex baseband). Rx: push the receiver's audio (or complex baseband), pull 48 kHz PCM and status.
// Level contract: the rx has a slow AGC on the received audio (any level from -40 dB to +6 dB re the tx output
// works); VoiceRx::setInputGain() sets a fixed gain instead (AGC off), setAutoGain(true) turns the AGC back on.
#pragma once
#include <complex>
#include <cstddef>
#include <memory>

namespace kaan {

constexpr int kVoiceAudioRate = 48000;   // PCM and real audio rate at the API
constexpr double kRxLatencySec = 1.7;    // decoded audio lags the received audio by about this (incl. look-ahead)
constexpr double kTxLatencySec = 0.06;   // PCM in -> audio out

struct VoiceStatus {
  bool locked = false;       // chirp sync + pilots tracked; false within about 1 s of the transmitter stopping
  float snr_db = -99;        // estimated SNR in the 2.4 kHz band (from the pilot bins); -99 = no signal
  float quality = 0;         // 0..1 heuristic (SNR and fade depth)
  float offset_hz = 0;       // SSB mistuning estimate
  float clock_ppm = 0;       // sample clock estimate
  double lock_time_s = -1;   // input time (since the rx started) of the last lock, -1 if never
};

class VoiceTx {
 public:
  VoiceTx();
  ~VoiceTx();
  void push(const float* pcm, size_t n);            // 48 kHz mono PCM, float -1..1
  // n samples of 48 kHz real audio (pilot comb + voice, 300-2700 Hz). Always returns n samples: with no PCM
  // queued the tx sends silence frames (pilots and sync keep running).
  void pull(float* out, size_t n);
  // complex baseband variant: analytic (USB, carrier at 0 Hz) signal at 48 kHz
  void pullBaseband(std::complex<float>* out, size_t n);
  // native rate paths (8 kHz audio, 16 kHz PCM) used by the bench tools
  void push16k(const float* pcm, size_t n);
  void pull8k(float* out, size_t n);
 private:
  struct Impl; std::unique_ptr<Impl> p_;
};

class VoiceRx {
 public:
  VoiceRx();
  ~VoiceRx();
  void setInputGain(float g);                                   // fixed gain on the received audio, switches the AGC off
  void setAutoGain(bool on);                                    // AGC on (default) or off (gain 1)
  void push(const float* audio, size_t n);                      // 48 kHz real audio from the receiver
  void pushBaseband(const std::complex<float>* iq, size_t n);   // 48 kHz analytic baseband
  size_t available() const;                                     // decoded 48 kHz PCM samples ready
  size_t pull(float* pcm, size_t max);                          // returns the number of samples written
  VoiceStatus status() const;
  void push8k(const float* audio, size_t n);                    // native 8 kHz path
  size_t pull16k(float* pcm, size_t max);                       // native 16 kHz PCM
 private:
  struct Impl; std::unique_ptr<Impl> p_;
};

}  // namespace kaan
