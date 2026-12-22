// KAAN-AM stereo (prototype): stereo inside an ordinary AM channel. Envelope = 1 + m(L+R)/2 exactly, L-R rides in the phase.
// Copyright (c) 2026 adswill. All rights reserved.
#pragma once
#include <complex>
#include <vector>
namespace kaan {
using cd = std::complex<double>;
constexpr double kAmFs = 32000;      // complex baseband sample rate of this prototype, carrier at 0 Hz

enum class AmMode { Mono = 0, Polar = 1, Linear = 2 };   // plain AM; C-QUAM-like polar (own); linear quadrature (envelope not exact)
struct AmParams {
    AmMode mode = AmMode::Polar;
    double depth = 0.8;       // m: peak depth of the mono (L+R)/2 on the envelope
    double k = 1.5;           // stereo strength: phase = atan(k*S/(1+M))
    double audioHz = 4500;    // audio bandwidth (SW 4500, MW 5000)
    double emitHz = 5000;     // emission filter edge (spectrum must look like AM)
    double flagToneDb = -30;  // 25 Hz tone on the L-R phase (amplitude 10^(dB/20) of full S): the receiver's stereo flag
    double sideHpHz = 60;     // L-R below this is dropped (receiver carrier loop lives down there)
    int channelKHz = 10;      // MW channel spacing, 9 or 10 (set by amMwPreset)
};
// MW channel presets: 10 kHz spacing (emission +-5.0 kHz, audio 4.8) or 9 kHz spacing (emission +-4.5 kHz, audio 4.3).
AmParams amMwPreset(int channelKHz);
// Width presets (full emission width in kHz): 9, 10 (= MW presets), 12, 16, 20. Sets audioHz and emitHz; the receiver scales its noise reference and equaliser band with them.
AmParams amWidthPreset(int widthKHz);
// L, R in [-1,1] at kAmFs. Returns complex baseband (carrier amplitude 1).
std::vector<cd> amTransmit(const std::vector<double>& L, const std::vector<double>& R, const AmParams& p);

struct AmRxOpts {
    bool stereo = true;       // false: only mono outputs
    bool wiener = false;      // LLSE-style spectral noise reducer on the sound
    bool gateSide = false;    // stereo flag off: L-R output muted (clean mono fallback)
    double flagOnRatio = 12, flagOffRatio = 4;   // side energy / expected noise energy: on above, off below (hysteresis)
    bool blind = true;        // blind per-bin equaliser: two-path model fitted to the sideband asymmetry (no pilots needed)
    double blindSmoothS = 0.3;   // time smoothing of the sideband statistics (s, zero-phase)
    double blindPrior = 0.02; // pull towards the single-path channel (real-tap channels are invisible to the asymmetry)
    double blindHold = 0.0;   // freeze the channel estimate while the carrier gain is below this fraction of its slow mean
    double blindMag = 0;      // 1: add the magnitude-shape grid fit (sees real-tap channels)
    double blindPhaseW = 3.0, blindMag2 = 0;
    double blindKal = 1.0;    // tracking gain of the tap state per refit (1 = take the fit as is)
    int est = 1;              // 1: ML tap estimator (absolute units, Viterbi over the tap grid)
    double mlSmoothS = 0.12, mlDelta = 0.6, mlNeff = 3, mlSigma = 0.12, mlRange = 2.2, mlTau = 0; int mlPoly = 5; int nb = 168;   // nb: equaliser/estimator bins (31.25 Hz each) = audio edge + margin; set by nbForWidth()
    double mlPrior = 0, mlEps = 0.1, mlFloor = 0.02, mlProfD = 0, mlSel = 110, mlTauMin = 24, mlGapOn = 1250, mlGapOff = 600;   // streaming tracker: multipath trusted once the best valid delay beats the best short delay by mlGapOn (accumulated cost), dropped below mlGapOff;   // mlTauMin: a 2-path fit with a delay shorter than this (samples) is treated as spectral-shape mismatch of the music, not a channel
    double mlTauDecay = 0.9, mlTauMargin = 20, mlTauEvery = 4;   // streaming receiver: delay evidence decays per recheck, switching margin, recheck period (s)
    double mlSrefS = 0;   // streaming: carrier-power reference for the tap units, running average over this many s (0: per window)
    double mlTauCenter = 0, mlTauSpan = 3;   // >0: tau search only around this value (samples), for block-wise tracking
    double blendD0 = 0.25;    // selectivity at which the L-R gain falls to 0.5
    double flatFadeDb = 2.0;  // single-path channel whose carrier fades more than this (rms dB): skip the blind equaliser
    double sideAlpha = 0;   // side (L-R) Wiener gain g = max(0, 1 - sideAlpha * N / P): N = expected noise power in the L-R output (carrier-normalised noise reference), P = measured L-R power (0.25 s); 0 disables
    double sideTau = 4;       // Hz, smoothing of P and N for the gain
    bool leakOn = true; double leakK = 1;   // multipath only: L-R power limited to leakK dB above its median ratio to M (fade bursts of tap/noise error)
    double leakFloor = 0, leakTau = 4;
    bool toneOut = true;      // subtract the known 25 Hz stereo flag tone from the L-R output (after detection)
    bool blend = true;        // L-R gain follows a measured L-R quality (graceful fall-back to mono)
    double agcHz = 2.5;
    double pllHz = 4;
    double carrierHz = 12;    // bandwidth of the carrier-fade follower (0: old slow AGC only)
};
struct AmRxOut { std::vector<double> mono, side; double carrierLostFrac = 0;
    std::vector<unsigned char> stereoFlag;   // per sample: 1 = L-R carries real content above the noise (0.25 s blocks, hysteresis)
    double stereoFrac = 0; double tau = 0, selGain = 0, tapRms = 0, tapRate = 0; bool multi = false; };   // tau: fitted 2-path delay (samples at kAmFs); selGain: single-path decision statistic   // mono=(L+R)/2, side=(L-R)/2 estimates
// KAAN-AM receiver: sync-lock on the carrier, envelope for L+R, phase for L-R.
AmRxOut amReceive(const std::vector<cd>& r, const AmParams& p, const AmRxOpts& o);
// An ordinary radio: IF filter, envelope detector, slow AGC, audio low-pass. mono=(L+R)/2 estimate.
// detuneHz: radio tuned that far off the carrier (the IF filter then cuts one sideband: the harsh case for phase-only pilots).
std::vector<double> amOrdinaryRadio(const std::vector<cd>& r, const AmParams& p, double detuneHz = 0);
// A good mono sync detector (coherent, PLL), for plain AM; optional Wiener.
std::vector<double> amSyncMono(const std::vector<cd>& r, const AmParams& p, bool wiener);

// incremental receiver core (used by AmstRx): push complex baseband at kAmFs, pull mono/side (double). Output lags the input by rxCoreLatencySeconds().
struct RxCore;
RxCore* rxCoreNew(const AmParams& p, const AmRxOpts& o); void rxCoreDelete(RxCore* c);
void rxCoreFlush(RxCore* c);
void rxCorePush(RxCore* c, const cd* x, size_t n); size_t rxCorePull(RxCore* c, double* m, double* s, size_t maxN); size_t rxCoreReady(const RxCore* c);
void rxCoreStatus(const RxCore* c, bool& stereo, double& cnr, double& tau, bool& lost); double rxCoreLatencySeconds(); double rxCoreStartupSeconds();
int nbForParams(const AmParams& p);   // equaliser bins for a width (168 for the 9/10 kHz presets)
// helpers
std::vector<double> firLowpass(double cutHz, int taps = 257);
std::vector<double> filt(const std::vector<double>& x, const std::vector<double>& h);   // zero-delay (compensated)
std::vector<cd> filtC(const std::vector<cd>& x, const std::vector<double>& h);
void fft(std::vector<cd>& a, bool inv);
}  // namespace kaan
