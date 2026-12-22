// KAAN-AM stereo: streaming sender and receiver (push/pull). Copyright (c) 2026 adswill. All rights reserved.
// AmstTx: push stereo PCM (inRate, [-1,1]), pull complex baseband at outRate (carrier at 0 Hz, amplitude 1).
// AmstRx: push complex baseband at inRate, pull stereo PCM at outRate, read the status. This header needs no other header of the library.
#pragma once
#include <complex>
#include <cstddef>
#include <memory>
namespace kaan {
using cd = std::complex<double>;
struct AmParams; struct AmRxOpts;   // library internals

struct AmstConfig {
    int widthKHz = 9;          // 9, 10, 12, 16 or 20
    bool stereo = true;        // false: plain mono AM
    double rxLatencySec = 0;   // receiver delay in seconds, 0.3..2.0 (0: the library's default)
};

class AmstTx {
public:
    explicit AmstTx(const AmstConfig& c = AmstConfig(), double outRate = 32000, double inRate = 48000);
    explicit AmstTx(const AmParams& p, double outRate = 32000, double inRate = 48000);
    ~AmstTx();
    void push(const float* L, const float* R, size_t n);
    size_t available() const;                       // complex samples ready
    size_t pull(cd* out, size_t maxN);
    double outRate() const { return outRate_; }
    double latencySeconds() const;                  // sound in to baseband out
private:
    struct Impl; std::unique_ptr<Impl> d_; double outRate_;
};

// locked: a carrier is present (noise alone does not lock). stereo: the station sends stereo. cnrDb: carrier-to-noise estimate in 10 kHz.
struct AmstStatus { bool stereo = false; double cnrDb = 0; double tauSamples = 0; bool carrierLost = false; double latencyS = 0; bool locked = false; };
class AmstRx {
public:
    explicit AmstRx(const AmstConfig& c = AmstConfig(), double inRate = 32000, double outRate = 48000);
    AmstRx(const AmParams& p, const AmRxOpts& o, double inRate = 32000, double outRate = 48000);
    ~AmstRx();
    void push(const cd* x, size_t n);
    void flush();                                   // end of input: emit what is still held back (call once, then pull)
    size_t available() const;                       // stereo frames ready
    size_t pull(float* L, float* R, size_t maxN);
    AmstStatus status() const;
    double latencySeconds() const;                  // input sample to output sample (excluding start-up)
    double startupSeconds() const;                  // first output appears after this much input
private:
    struct Impl; std::unique_ptr<Impl> d_;
};
}  // namespace kaan
