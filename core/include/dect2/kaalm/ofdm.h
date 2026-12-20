// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KAAL-M parametric OFDM building blocks: a real-passband modulator and a frame demodulator for an audio-rate HF channel.
//
// Frame = one known preamble symbol (every carrier carries a BPSK pilot) + nSymbols data symbols, each with a cyclic prefix.
// Data symbols carry scattered pilots (pattern Dx x Dy) and continual pilots. Cells of a frame are placed by a combined
// frequency (per symbol permutation) and time (round robin over symbols) interleaver, so neighbouring code bits land far apart
// in both. Signal model: z[n] = sum_k X_k exp(j 2 pi bin_k n / N), transmitted x = Re z (scaled to a fixed RMS). The receiver
// builds the analytic signal (exact, FFT based), finds symbol timing and the fractional carrier offset from the cyclic prefix,
// the integer offset and the frame start from the preamble, estimates the channel from the pilots (time then frequency
// interpolation, with the timing slope removed), and returns soft bits (LLR > 0 means bit 0) in transmit code-bit order.
// Limits: one frame per call; the carrier offset search is +-maxCfoHz (default 5000); carriers must sit above ~300 Hz and below fs/2.
#pragma once
#include <complex>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace dect2::kaalm {

using cf = std::complex<float>;

// In place radix-2 complex FFT (size must be a power of two). inverse = true gives the unnormalised inverse.
void fft(std::vector<cf>& a, bool inverse);
// Analytic signal of a real buffer (negative frequencies removed by an exact FFT; length is kept).
std::vector<cf> analyticSignal(const float* x, size_t n);

// ---- QAM with Gray labelling --------------------------------------------------------------------------------------
// bitsPerCell is 2 (QPSK), 4 (16-QAM) or 6 (64-QAM). Bit order inside a cell: first half of the bits = I axis (MSB first), second half = Q.
// Constellations have unit average power.
// shaped (64-QAM only, ignored for the others): the same labels on four unevenly spaced levels per axis instead of the square grid's, which
// need less signal at the code rate 18/24. Part of the signal format.
constexpr float kShapedLevels[4] = {0.14145f, 0.40031f, 0.71492f, 1.14396f};
cf qamMap(const uint8_t* bits, int bitsPerCell, bool shaped = false);
// Max-log LLRs (positive = bit 0) for an equalised cell y with complex noise variance noiseVar (after equalisation).
void qamDemap(cf y, float noiseVar, int bitsPerCell, float* llr, bool shaped = false);
// 64 points on four rings of 16. Label bits 0 .. 3: the place on the ring, Gray coded all the way round (bits 0 and 1 are the quadrant); bits 4 and 5: the
// ring, Gray coded from the innermost. Every quadrant is a quarter turn of the first, where a ring has points at kRingAngles a, b and at 90 - b, 90 - a degrees.
// Unit average power. Made for the code rate 18/24. Part of the signal format (docs/KAALM-RINGS.md).
constexpr float kRingRadii[4] = {0.3960f, 0.7395f, 1.0700f, 1.4667f};
constexpr float kRingAngles[4][2] = {{15.17f, 31.03f}, {11.55f, 33.30f}, {12.09f, 33.99f}, {11.15f, 33.65f}};
constexpr float kRingSpacing = 0.107f;   // between the closest two
cf ringMap(const uint8_t* bits);
void ringDemap(cf y, float noiseVar, float* llr);   // as qamDemap
cf ringNearest(cf y);

// ---- configuration ------------------------------------------------------------------------------------------------
struct OfdmConfig {
    double fs = 48000;          // audio sample rate
    int fftSize = 512;          // N (power of two); subcarrier spacing = fs / N
    int numCarriers = 48;       // K used carriers (occupied bandwidth = K * fs / N)
    int cpLen = 96;             // cyclic prefix samples
    double centerHz = 2550;     // centre of the occupied band
    int bitsPerCell = 2;        // 2, 4, 6
    bool shaped64 = false;      // 64-QAM with the uneven levels (qamMap)
    bool rings64 = false;       // the 64 points on rings instead (ringMap); shaped64 is false then
    // This many of a frame's data cells carry robustBits (2: four points, 4: 16) whatever bitsPerCell says: they get through with less signal. They are spread evenly
    // over the symbols and the carriers (OfdmLayout::isRobust). 0: every cell has bitsPerCell. Part of the signal format (docs/KAALM-M2.md).
    int robustCells = 0, robustBits = 4;
    int nSymbols = 20;          // data symbols per frame (not counting the preamble)
    int pilotDx = 6;            // scattered pilot spacing in carriers
    int pilotDy = 2;            // scattered pilot period in symbols (Dx must be a multiple of Dy)
    int contSpacing = 24;       // continual pilot spacing in carriers (0 = only the two band edges)
    float pilotBoost = 1.33f;   // pilot amplitude relative to unit-power data
    uint32_t seed = 0x4b41414du;   // pilot / preamble sequence seed
    // >= 0: the coreCarriers carriers around the centre (from carrier numCarriers / 2 - coreCarriers / 2) of the preamble are a core shared by all signals
    // that have one: the signs of its adjacent carrier products are a fixed sequence times the Walsh word of this number (0..15). So one correlation
    // finds any of them and says which. The other preamble carriers follow the seed. Part of the signal format. -1: no core, all carriers follow the seed.
    int preambleWord = -1;
    int coreCarriers = 177;         // 16 n + 1: every chip of a word n times, spread over the core
    uint32_t coreSeed = 0x4b414143u;   // of the core's fixed sequence ("KAAC"): signals with another one do not see each other
    float clipRatioDb = 0;      // PAPR clip level above RMS in dB (0 = no clipping); clip + filter iterations
    int clipIterations = 3;
    // Raised-cosine edges on every symbol (0 = rectangular): the first taperHead and last taperTail samples fade in and out, so the symbol joins
    // are continuous (a rectangular join is a step of the size of the signal, which spreads over the whole band next to the channel).
    // Both stay inside what the receiver never reads: its FFT window starts cpLen / 4 into the symbol and ends before the last cpLen * 3 / 4.
    int taperHead = 0, taperTail = 0;
    // Overlapped symbol joins (0 = off): each data symbol fades in over wolaLen samples of its prefix extended further back, added on top of the
    // previous symbol's last wolaLen samples while that one fades out, so every join is a smooth cross-fade instead of a dip (keep wolaLen
    // <= cpLen * 3 / 4); the frame's preamble keeps taperHead and its last symbol fades out over wolaLen.
    int wolaLen = 0;
    int wolaHead = 0;   // and the cross-fade goes on wolaHead samples into the symbol's own prefix (keep it <= cpLen / 4, like taperHead)
    // Active constellation extension before the clip (0 = off): the outer points of the data cells move outward only, away from the decision
    // borders, where it lowers the peaks; pilots and the preamble keep their values. aceDb: target peak above the data RMS, aceCap: the
    // farthest an outer point moves, in times its own axis value.
    int aceIterations = 0;
    float aceDb = 4.f, aceCap = 2.f;
    bool preambleAbsClip = false;   // clip the preamble at the data symbols' absolute level (not 2 dB under its own RMS ratio)
    float outRms = 0.2f;        // RMS of the transmitted audio
    double maxCfoHz = 5000;     // receiver carrier offset search range (tuner clock errors reach kHz at VHF: 30 ppm at 150 MHz is 4.5 kHz)
    // Receiver only: the signal arrives this many bins above centerHz (baseband moved up by another amount than it was moved down). Not the same as another
    // centerHz: a carrier's phase advances by its bin times the prefix from symbol to symbol, and that stays the one of centerHz.
    int rxShiftBins = 0;
    // How KAAL is told apart on a waterfall (both ends must agree):
    float preambleBoost = 1.f;  // preamble amplitude relative to unit-power data: above 1 it shows as a bright line once per frame, and is easier to find
    bool stripes = false;       // two groups of carriers near the lower edge stay empty (24 wide and 10 wide: about 560 and 230 Hz): two dark lines. Bands of 400 carriers (9.4 kHz) up.
};

constexpr int kCoreWords = 16;
int coreSign(uint32_t coreSeed, int pair);   // the fixed sequence, +1 or -1, pair 0..coreCarriers - 2; a word w multiplies it by (-1)^popcount(w & pair % 16)

// Presets for the occupied bandwidths of the KAAL-M profiles: 4.5, 9.5 and 18 kHz (spacing 93.75 Hz, N = 512, 2.0 ms cyclic prefix).
OfdmConfig ofdmPreset(double bandwidthHz, int bitsPerCell, int nSymbols);

// ---- layout shared by both ends -----------------------------------------------------------------------------------
class OfdmLayout {
public:
    explicit OfdmLayout(const OfdmConfig& c);
    // The number of data cells of a frame, exactly what dataCellsPerFrame() of a layout built from c gives (and the same exceptions), without
    // building it: the profile planner asks this for thousands of carrier counts, and building each layout took seconds in all.
    static size_t countDataCells(const OfdmConfig& c);
    const OfdmConfig& cfg() const { return c_; }
    int symbolLen() const { return c_.fftSize + c_.cpLen; }
    int frameSamples() const { return (c_.nSymbols + 1) * symbolLen(); }
    double spacingHz() const { return c_.fs / c_.fftSize; }
    double bandwidthHz() const { return c_.numCarriers * spacingHz(); }
    int coreCarrier() const { return c_.numCarriers / 2 - c_.coreCarriers / 2; }   // the first one, of a signal that has a core
    int firstBin() const { return t_->firstBin; }                       // FFT bin of carrier 0
    // data symbol s (0..nSymbols-1), carrier k: is it a pilot, and its value
    bool isPilot(int s, int k) const;
    cf pilotValue(int s, int k) const;                              // boosted BPSK
    cf preambleValue(int k) const;                                  // BPSK times preambleBoost; 0 on an empty carrier
    // an empty carrier of the two stripes
    bool isEmpty(int k) const { return c_.stripes && c_.numCarriers >= 400 && ((k >= 24 && k < 48) || (k >= 64 && k < 74)); }
    int dataCellsInSymbol(int s) const { return (int)t_->dataCarriers[s].size(); }
    size_t dataCellsPerFrame() const { return t_->cells.size(); }
    size_t bitsPerFrame() const { return t_->cells.size() * c_.bitsPerCell - (size_t)c_.robustCells * (c_.bitsPerCell - c_.robustBits); }
    // code cell j: one of OfdmConfig::robustCells, its number of bits, and its first bit in the frame's code bits (cells in code order, without gaps)
    bool isRobust(size_t j) const { return !t_->robust.empty() && t_->robust[j]; }
    int cellBits(size_t j) const { return isRobust(j) ? c_.robustBits : c_.bitsPerCell; }
    size_t cellBit0(size_t j) const { return t_->robust.empty() ? j * c_.bitsPerCell : t_->bit0[j]; }
    // code cell j -> (symbol, carrier); the interleaver
    struct Cell { uint16_t sym, car; };
    const std::vector<Cell>& cells() const { return t_->cells; }
private:
    OfdmConfig c_;
    // The tables depend on a few fields of the config only, and building them is the cost of a layout: equal ones are built once per process and shared.
    struct Tables {
        int firstBin = 0;
        std::vector<std::vector<int>> dataCarriers;   // per symbol, ascending carriers
        std::vector<Cell> cells;
        std::vector<uint8_t> robust;    // per code cell (empty without robust cells)
        std::vector<uint32_t> bit0;     // per code cell, with robust
        std::vector<uint8_t> contMask;
        std::vector<int8_t> core;   // signs of the preamble's core carriers (empty without one)
    };
    std::shared_ptr<const Tables> t_;
};

// ---- modulator ----------------------------------------------------------------------------------------------------
class OfdmModulator {
public:
    explicit OfdmModulator(const OfdmConfig& c) : L_(c) {}
    const OfdmLayout& layout() const { return L_; }
    // bits: 0/1 values, length bitsPerFrame() (shorter input is padded with zeros). Returns frameSamples() audio samples.
    std::vector<float> modulateFrame(const std::vector<uint8_t>& bits, const std::function<float(int, int)>& gain = {}) const;   // gain(symbol, carrier): amplitude of each carrier (imprint.h)
    // Peak to average power ratio (dB) of a buffer.
    static float paprDb(const std::vector<float>& x);
private:
    OfdmLayout L_;
};

// ---- receiver -----------------------------------------------------------------------------------------------------
struct OfdmAcq {
    bool found = false;
    int frameStart = 0;      // first sample of the preamble symbol's cyclic prefix
    double cfoHz = 0;        // total carrier offset (received = transmitted + cfoHz)
    float metric = 0;        // preamble correlation quality 0..1
    float rank = 0;          // the same sum in units of what random signs give (about sqrt(K - 1) for a clean preamble of K carriers, 1 for noise): comparable between seeds
};
struct OfdmSearch {
    std::vector<OfdmAcq> acq;   // this receiver's signal, then the others'
    OfdmAcq unknown;            // a preamble core with a word that none of them has: a later level or format (no carrier offset: its place is not known)
    int unknownWord = -1;
};
struct OfdmFrame {
    std::vector<float> llr;  // bitsPerFrame() soft bits, transmit code-bit order, > 0 means 0
    float snrDb = 0;         // estimated per-cell SNR after equalisation
    double residualCfoHz = 0;   // remaining offset seen by the pilots (feed back into the AFC)
    std::vector<cf> eqCells;    // equalised data cells in code order (for constellation views)
    std::vector<float> cellNoiseVar;   // complex noise variance of every equalised cell (the one used for llr): a faded cell is noisier
    double timingSamples = 0;   // measured frame start error: the frame began this many samples after `start` (move the start by it); 0 when the channel's mean delay sits at the window's nominal place
    std::vector<cf> echoes;     // where the echoes lie: the mean product of the channel at two reference tones 0, 1, .. steps of their grid apart, for a delay of 0 at `start` (EchoPlace)
};
// Known transmitted cells for a data aided second pass: cells[j] is the unit-power constellation point of code cell j, known[j] says
// whether the decoder is sure of it (its codeword converged). Cells with known = 0 are ignored by the estimate.
struct OfdmAid {
    const std::vector<cf>* cells = nullptr;
    const std::vector<uint8_t>* known = nullptr;
    int timeHalf = 1, freqHalf = 2;   // smoothing window half sizes in symbols and carriers
    bool keepNoise = false;           // keep the pilot based noise estimate (the known cells were picked for being clean: their residual is too small)
};

class OfdmReceiver {
public:
    explicit OfdmReceiver(const OfdmConfig& c) : L_(c) {}
    const OfdmLayout& layout() const { return L_; }
    // Find the first complete frame in z (analytic signal): symbol timing and fractional offset from the cyclic prefix,
    // integer offset and frame start from the preamble. z needs at least two frames of samples when the start is unknown.
    // otherTiming: use the second cyclic-prefix timing peak, if there is one (a second signal of the same symbol length beside ours has its own; see acquire)
    OfdmAcq acquire(const std::vector<cf>& z, bool otherTiming = false) const;
    // The same search, also for the signals of other receivers (same sample rate, FFT size, prefix and frame length; any width, seed and place). The result for
    // this one does not depend on them. At most one of the others with the same seed, and one of those with a preamble word, is found.
    OfdmSearch search(const std::vector<cf>& z, bool otherTiming, const std::vector<const OfdmReceiver*>& others) const;
    // Demodulate the frame starting at `start` after removing a carrier offset of cfoHz. Needs frameSamples() samples from start.
    OfdmFrame demodulateFrame(const std::vector<cf>& z, int start, double cfoHz) const;
    // The same with the channel estimate refined from decoded (re-encoded) data cells as extra pilots.
    OfdmFrame demodulateFrameAided(const std::vector<cf>& z, int start, double cfoHz, const OfdmAid& aid) const;
    void smoothEstimate(const std::vector<std::vector<cf>>& Y, std::vector<std::vector<cf>>& H, const std::vector<uint8_t>& hot, double theta, double omega, double rho) const;
private:
    OfdmFrame demod(const std::vector<cf>& z, int start, double cfoHz, const OfdmAid* aid) const;
    OfdmLayout L_;
    std::vector<cf> symbolBins(const std::vector<cf>& z, int symStart, double cfoHz) const;   // of the carriers
    std::vector<cf> symbolBins(const std::vector<cf>& z, int symStart, double cfoHz, int first, int count) const;   // of any FFT bins (they wrap, so a band near DC reaches negative frequencies)
};

}  // namespace dect2::kaalm
