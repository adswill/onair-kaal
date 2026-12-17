// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KAAL-M continuous OFDM receiver front end: turns an endless audio stream into demodulated frames.
//
// Search gate: while unlocked, every new sample feeds an incremental cyclic prefix correlation (the analytic signal made once per block, a running lag-N product
// and per-phase sums over the last frame; a few operations per sample). The full search below only runs when that correlation shows a peak well above
// its own median, so a receiver that has nothing to find costs a few percent of what the windowed search cost.
// Search: the cyclic prefix correlation and the preamble (OfdmReceiver::acquire) on a sliding window of one frame plus three symbols, every F/12 samples; the lock needs only the preamble and a few symbols after it.
// A match no better than chance gives an unsure lock: its frame is tried, but the search goes on beside it and a better match replaces it.
// Tracking: each frame start is predicted from the last one plus a sample clock drift estimate; the pilot phase slope of every frame
// corrects the timing, the pilot phase rotation corrects the carrier offset (AFC). Frames with a bad estimated SNR are counted;
// after `maxBad` in a row (a fade longer than the tracker coasts through) the receiver searches again. Carrier offsets up to
// +-cfg.maxCfoHz are acquired; the tracker follows drift beyond that.
#pragma once
#include "dect2/kaalm/ofdm.h"
#include <cstdint>
#include <deque>
#include <memory>
#include <vector>

namespace dect2::kaalm {

class EchoPlace;

struct OfdmStreamFrame {
    uint64_t startSample = 0;          // absolute index of the frame's first sample in the fed stream
    double cfoHz = 0;                  // carrier offset used for this frame
    bool good = false;                 // estimated SNR above the lock threshold
    int signal = 0;                    // which of the stream's configurations it has (see OfdmStream)
    OfdmFrame frame;                   // soft bits etc. (all zero when not good)
    std::shared_ptr<const std::vector<cf>> z;   // analytic window the frame was cut from (for the aided second pass)
    int zStart = 0;                    // frame start inside z
};

struct OfdmStreamStatus {
    bool locked = false;
    double cfoHz = 0;
    float snrDb = 0;                   // last frame
    double driftPpm = 0;               // estimated sample clock offset (positive: the transmitter clock runs slow)
    uint64_t frames = 0, searches = 0, relocks = 0, badFrames = 0;
    uint64_t gateSkips = 0;            // search steps the cheap cyclic prefix gate rejected (no analytic signal, no acquire)
    bool newerFormat = false;          // the signal there now has the preamble of a later level or format than the stream's configurations
    int newerWord = -1;                // ... its code word
    float gateRatio = 0;               // last gate statistic: strongest cyclic prefix correlation peak over the median of all timing phases
};

class OfdmStream {
public:
    // others: configurations with another preamble, and perhaps another width, place and other pilots; sample rate, symbols and frame length are the same. A search looks
    // for all of them and follows the one whose preamble matches best; while locked only that one is looked at. Signal 0 is c, 1.. the others.
    explicit OfdmStream(const OfdmConfig& c, const std::vector<OfdmConfig>& others = {});
    ~OfdmStream();
    const OfdmReceiver& receiver() const { return rx_; }
    const OfdmLayout& layout() const { return rx_.layout(); }
    void reset();
    // The radio's centre moved by deltaHz (the stream goes on): the signal moved by -deltaHz in the band. hard: forget the lock and the buffered samples (a new
    // station); otherwise keep the lock and move the carrier offset with it.
    void retuned(double deltaHz, bool hard);
    void feed(const float* x, size_t n);
    // The analytic signal itself (the band at the OFDM's own centre frequency, as analyticSignal() of the real signal would give): a stream takes one kind of input
    // for its whole life.
    void feedComplex(const cf* z, size_t n);
    bool pop(OfdmStreamFrame& out);                // next demodulated frame, in order
    // The aided second pass on a popped frame.
    OfdmFrame refine(const OfdmStreamFrame& f, const OfdmAid& aid) const;
    void confirm();                                // a frame of this lock decoded: stop searching beside it
    const OfdmStreamStatus& status() const { return st_; }
    float minSnrDb = -4.f;                         // a frame below this counts as bad
    int maxBad = 3;                                // consecutive bad frames before a new search
private:
    void process();
    void search();                                 // one step of the search, when enough new samples are there
    size_t bufSize() const;
    std::vector<cf> analyticAt(size_t off, size_t n) const;   // the analytic signal of n samples of the history from off
    void trim(size_t keep);
    void analyticAdvance();                        // extend z_ over the new samples of buf_
    void gateReset();
    void gateAdvance();                            // feed the gate every sample of buf_ it has not seen
    bool gatePass();                               // does the correlation show a peak worth a full acquire?
    const OfdmReceiver& active() const { return receiverOf(on_); }
    const OfdmReceiver& receiverOf(int signal) const { return signal ? *others_[(size_t)signal - 1] : rx_; }
    OfdmReceiver rx_;
    std::vector<std::unique_ptr<const OfdmReceiver>> others_;   // signals 1..
    std::vector<const OfdmReceiver*> otherPtrs_;
    int on_ = 0;                                   // the signal of the lock
    uint64_t newerAt_ = 0;                         // frame start of the last preamble of an unknown format (0: none)
    std::vector<float> buf_;                       // history (real input)
    std::vector<cf> cbuf_;                         // history (complex input, already analytic)
    bool cplx_ = false;
    uint64_t base_ = 0;                            // absolute index of buf_[0]
    uint64_t failingSince_ = 0;                    // stream position of the first failed search of this run (0: none): after 1.5 frames of them every other frame's searches use the second timing peak
    bool locked_ = false, tentative_ = false;      // tentative: found in a partial window, not yet confirmed by a good frame
    bool unsure_ = false;                          // locked on a match that chance gives too: the search goes on until confirm() or a sure match
    bool far_ = false;                // unsure only because the match is far from where the receiver is tuned (a neighbour perhaps)
    int unsureFrames_ = 0;                         // good frames of the unsure lock
    float rank_ = 0;                               // OfdmAcq::rank of the lock's match
    double nextStart_ = 0;                         // absolute, fractional
    double cfo_ = 0, drift_ = 0;                   // drift in samples per frame
    std::unique_ptr<EchoPlace> echoes_;            // where the signal's paths arrive: they say where its window goes
    int bad_ = 0;
    size_t searchedAt_ = 0;                        // buffer length at the last search
    OfdmStreamStatus st_;
    std::deque<OfdmStreamFrame> out_;
    // analytic signal of buf_ (absolute index of z_[0] is base_) and the gate state
    bool zStale_ = true, gateStale_ = true;
    std::vector<cf> z_;                            // only for a real input: a complex input is its own analytic signal (cbuf_), never copied
    const std::vector<cf>& zv() const { return cplx_ ? cbuf_ : z_; }
    uint64_t zPos_ = 0;                            // next sample that has no analytic value yet
    uint64_t gateNext_ = 0, gateFirst_ = 0;        // next sample whose lag-N product is not in the sums yet; first sample of this run of sums
    int gateN_ = 0, gateCp_ = 0, gateP_ = 0;
    size_t gateR_ = 0;                             // length of the rolling window in samples (whole symbol periods)
    std::vector<cf> gateRing_;                     // last cp lag-N products
    std::vector<float> gateRingE_;
    std::vector<cf> gateV_;                        // cp-window sums per start sample, over the rolling window
    std::vector<float> gateVE_;
    std::vector<std::complex<double>> gateS_;      // per timing phase sums of gateV_
    std::vector<double> gateE_;
    std::complex<double> gateAcc_ = 0;
    double gateAccE_ = 0;

};

}  // namespace dect2::kaalm
