// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// onair-kaal: transmitting through a transceiver. RigTxSink wraps the sound-card sink: the radio is keyed (PTT) at the first sample, after a lead delay
// of silence, and released after a tail of silence, on close, on a write error, on destruction and by a watchdog. Never refuses by band or licence.
// TuneRunner sends one steady tone for tuning an antenna tuner. Both work with any TxSink (tests use a recording one).
#pragma once
#include "rig_control.h"
#include "dect2/source/source.h"
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace kaalapp {

struct RigTxConfig {
    double leadSec = 0.15, tailSec = 0.15;   // PTT before the first sound, and after the last
    double watchdogSec = 600;                // PTT is released after this long keyed (0: no watchdog)
    std::shared_ptr<std::atomic<float>> meter;   // the peak of the last block sent is put here (the Radio tab's level meter); may be empty
    double shiftHz = 0;                      // a signal centred on 0 Hz (KAAL-M ...): moved up by this much before the real part goes to the sound card, so it does not fold
};

class RigTxSink : public dect2::TxSink {
public:
    // inner: the sound card (dect2::makeAudioTxSink, mono) or a stand-in
    RigTxSink(std::shared_ptr<RigService> rig, std::unique_ptr<dect2::TxSink> inner, const RigTxConfig& c) : rig_(std::move(rig)), inner_(std::move(inner)), cfg_(c) {}
    ~RigTxSink() override { close(); }
    bool open(const dect2::TxTune& t, std::string& err) override { return inner_->open(t, err); }   // the radio is keyed at the first write, not here
    bool write(const dect2::cf32* x, size_t n, std::string& err) override;
    void close() override;
    double sampleRate() const override { return inner_->sampleRate(); }
    std::string name() const override { return "radio"; }
    bool basebandOnly() const override { return true; }
    bool takesIq() const override { return false; }
    bool anyRate() const override { return inner_->anyRate(); }
    bool realtime() const override { return inner_->realtime(); }
    // the real part of a signal centred on 0 Hz moved up by shiftHz (phase carries on from block to block); what the sound card gets for such a signal
    static void shiftUp(const dect2::cf32* x, size_t n, double shiftHz, double rate, double& phase, std::vector<dect2::cf32>& out);
    float peak() const { return peak_.load(); }          // the level meter: peak of the last block sent, 0 .. 1
    bool tripped() const { return tripped_.load(); }     // the watchdog released PTT
private:
    void release();
    void watch();
    bool silence(double sec, std::string& err);
    std::shared_ptr<RigService> rig_;
    std::unique_ptr<dect2::TxSink> inner_;
    RigTxConfig cfg_;
    bool keyed_ = false;
    std::mutex mu_;                      // keyed_ and the watchdog
    std::condition_variable cv_;
    std::thread dog_;
    bool dogStop_ = false;
    std::atomic<bool> tripped_{false};
    std::atomic<float> peak_{0};
    double shiftPhase_ = 0;
    std::vector<dect2::cf32> shifted_;
};

// One steady tone, for the antenna tuner: audio frequency, level (times the sound card's level) and time.
class TuneRunner {
public:
    ~TuneRunner() { stop(); join(); }
    // makeSink gives the sound-card sink (mono, 48 kHz). false: err says why in plain words
    bool start(std::shared_ptr<RigService> rig, std::function<std::unique_ptr<dect2::TxSink>()> makeSink, const RigTxConfig& c, double toneHz, float level, double seconds, std::string& err);
    void stop() { stop_ = true; }
    void join() { if (th_.joinable()) th_.join(); }
    bool running() const { return running_.load(); }
    double maxSwr() const { return maxSwr_.load(); }       // highest SWR the radio reported while the tone was on, 0: none
    double lastPower() const { return power_.load(); }
    std::string result() const { std::lock_guard<std::mutex> l(mu_); return result_; }
private:
    std::thread th_;
    std::atomic<bool> stop_{false}, running_{false};
    std::atomic<double> maxSwr_{0}, power_{0};
    mutable std::mutex mu_;
    std::string result_;
};

}  // namespace kaalapp
