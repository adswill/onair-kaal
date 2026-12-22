// KAAN-AM stereo: streaming sender and receiver (push/pull). Copyright (c) 2026 adswill. All rights reserved.
// AmstTx: push stereo PCM (inRate, default 48 kHz, [-1,1]), pull complex baseband at outRate (carrier at 0 Hz, amplitude 1), ready for an AM/IQ transmitter.
// AmstRx: push complex baseband at inRate, pull stereo PCM at outRate + status. Both bounded latency, no allocation growth.
#pragma once
#include "kaan/amst.h"
#include <deque>
#include <memory>
namespace kaan {
struct Resampler;   // internal windowed-sinc polyphase resampler (real or complex)

class AmstTx {
public:
    AmstTx(const AmParams& p = AmParams(), double outRate = 32000, double inRate = 48000);
    ~AmstTx();
    void push(const float* L, const float* R, size_t n);
    size_t available() const;                       // complex samples ready
    size_t pull(cd* out, size_t maxN);
    double outRate() const { return outRate_; }
    double latencySeconds() const;                  // sound in to baseband out (fixed filter delay)
private:
    struct Impl; std::unique_ptr<Impl> d_; double outRate_;
};

struct AmstStatus { bool stereo = false; double cnrDb = 0; double tauSamples = 0; bool carrierLost = false; double latencyS = 0; bool locked = false; };
class AmstRx {
public:
    AmstRx(const AmParams& p = AmParams(), const AmRxOpts& o = AmRxOpts(), double inRate = 32000, double outRate = 48000);
    ~AmstRx();
    void push(const cd* x, size_t n);
    void flush();                                   // end of input: emit the last ~0.4 s still held back (call once, then pull)
    size_t available() const;                       // stereo frames ready
    size_t pull(float* L, float* R, size_t maxN);
    AmstStatus status() const;                      // stereo flag, carrier-to-noise estimate (10 kHz), delay of the strongest echo
    double latencySeconds() const;                  // worst case, input sample to output sample (excluding start-up)
    double startupSeconds() const;                  // first output appears after this much input
private:
    struct Impl; std::unique_ptr<Impl> d_;
};
}  // namespace kaan
