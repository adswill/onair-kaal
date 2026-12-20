// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// The channel filter of a KAAL-M receiver whose signal comes in several widths (the protection levels, dect2::kaalm::protectionLevels), and the plan that
// sets it: wide until a superframe decodes, then just the signal found. A strong neighbour inside the filter hides the signal's timing, so a search that finds
// nothing while wide tries the width of each level in turn.
#pragma once
#include <cstdint>
#include "dect2/common/ring.h"
#include "dect2/common/window.h"
#include "dect2/dsp/fftutil.h"
#include "dect2/kaalm/profile.h"
#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

namespace kaalapp {

// A linear phase band-pass around any centre (overlap-save). Every band has the same number of taps, so the same delay: the band can change while a signal runs
// through it, and what lies inside both bands goes on without a step.
class BandFilter {
public:
    static constexpr double kTransHz = 200;   // from the pass edge to 65 dB down
    void init(double rate) {
        rate_ = rate;
        int n = 2048;
        while (n * 48000.0 < 2048 * rate * 0.999) n *= 2;
        fft_.reset(new dect2::Fft(n));
        taps_ = n / 2 - 1;   // odd
        H_.assign((size_t)n, dect2::cf32(0, 0));
        reset();
    }
    bool ready() const { return fft_ != nullptr; }
    int delay() const { return (taps_ - 1) / 2; }   // samples, without the block's own
    void reset() { in_.assign(fft_ ? (size_t)(taps_ - 1) : 0, dect2::cf32(0, 0)); spec_.assign(fft_ ? (size_t)fft_->size() : 0, 0.f); }
    // Whether something other than the signal at offHz (widthHz wide) is on the tuned centre: the input's level within nearHz of it, outside that signal, against
    // the quietest tenth of the span. Medians: a tuner's spike at its centre is not a signal.
    bool centreBusy(double nearHz, double offHz, double widthHz, double spanHz) const {
        const int n = fft_->size();
        std::vector<float> near, all;
        for (int i = 0; i < n; i++) {
            const double f = (i < n / 2 ? i : i - n) * rate_ / n;
            if (std::fabs(f) <= spanHz) all.push_back(spec_[(size_t)i]);
            if (std::fabs(f) <= nearHz && std::fabs(f - offHz) > 0.5 * widthHz + 150) near.push_back(spec_[(size_t)i]);
        }
        if (near.size() < 10) return false;
        std::nth_element(near.begin(), near.begin() + (long)(near.size() / 2), near.end());
        std::nth_element(all.begin(), all.begin() + (long)(all.size() / 10), all.end());
        return near[near.size() / 2] > 4 * all[all.size() / 10];
    }
    void setBand(double centreHz, double passHalfHz) {
        const int n = fft_->size();
        const double fc = std::min(0.5, (passHalfHz + 0.5 * kTransHz) / rate_), beta = 0.1102 * (65.0 - 8.7), i0b = dect2::window::besselI0(beta), mid = 0.5 * (taps_ - 1);
        std::vector<double> h((size_t)taps_);
        double sum = 0;
        for (int k = 0; k < taps_; k++) {
            const double x = k - mid, r = x / mid;
            h[(size_t)k] = (std::fabs(x) < 1e-12 ? 2 * fc : std::sin(2 * M_PI * fc * x) / (M_PI * x)) * dect2::window::besselI0(beta * std::sqrt(std::max(0.0, 1 - r * r))) / i0b;
            sum += h[(size_t)k];
        }
        std::fill(H_.begin(), H_.end(), dect2::cf32(0, 0));
        for (int k = 0; k < taps_; k++) {
            const double a = 2 * M_PI * centreHz / rate_ * (k - mid), g = h[(size_t)k] / (sum * n);   // the phase counts from the middle tap: the same for every centre
            H_[(size_t)k] = dect2::cf32((float)(g * std::cos(a)), (float)(g * std::sin(a)));
        }
        fft_->forward(H_.data());
    }
    void process(std::vector<dect2::cf32>& b) {   // in place; the output comes in blocks
        const size_t n = (size_t)fft_->size(), hl = (size_t)taps_ - 1, hop = n - hl;
        in_.insert(in_.end(), b.begin(), b.end());
        b.clear();
        size_t at = 0;
        for (; in_.size() - at >= n; at += hop) {
            blk_.assign(in_.begin() + (long)at, in_.begin() + (long)(at + n));
            fft_->forward(blk_.data());
            for (size_t i = 0; i < n; i++) { spec_[i] += 0.03f * (std::norm(blk_[i]) - spec_[i]); blk_[i] *= H_[i]; }   // the spectrum over about a second
            fft_->inverse(blk_.data());
            b.insert(b.end(), blk_.begin() + (long)hl, blk_.end());
        }
        in_.erase(in_.begin(), in_.begin() + (long)at);
    }

private:
    double rate_ = 48000;
    int taps_ = 1;
    std::unique_ptr<dect2::Fft> fft_;
    std::vector<dect2::cf32> H_, in_, blk_;
    std::vector<float> spec_;
};

// Which band the filter passes now. tick() after every block.
class ChannelPlan {
public:
    static constexpr double kGuardHz = 5300;      // wide: the receiver searches +-5 kHz
    static constexpr double kMarginHz = 75;       // narrow: beyond the signal's own edge
    static constexpr double kTrySeconds = 3.0;    // one width of the search
    static constexpr double kRecentreHz = 30;

    // sampleRate: the receiver's; levels that need more are not looked for
    void init(dect2::kaalm::ProfileId id, int sampleRate) {
        const auto& p = dect2::kaalm::profileById(id);
        widths_.clear();
        for (const auto& l : dect2::kaalm::protectionLevels(id)) if (l.sampleRate <= sampleRate) widths_.push_back(l.widthHz);
        for (const auto& l : dect2::kaalm::backupLevels(id)) if (l.sampleRate <= sampleRate) widths_.push_back(l.widthHz);
        for (const auto& l : dect2::kaalm::poolLevels(id)) if (l.sampleRate <= sampleRate) widths_.push_back(l.widthHz);
        on_ = !widths_.empty();
        widths_.push_back(p.widthHz());   // the first code family
        std::sort(widths_.begin(), widths_.end());
        widest_ = widths_.back();
        frame_ = p.superframeSeconds();
        wideFor_ = std::max(kTrySeconds, 2 * frame_ + 0.8);   // to the end of the first whole superframe, wherever the receiver came in
        lostAfter_ = std::max(kTrySeconds, 1.5 * frame_);
        reset();
    }
    bool on() const { return on_; }          // off: the profile has one width only
    bool wide() const { return mode_ == Mode::Wide; }
    bool found() const { return mode_ == Mode::Found; }
    double centreHz() const { return centre_; }
    double passHalfHz() const { return half_; }
    double narrowestHz() const { return widths_.front(); }
    void reset() { next_ = 0; asideTried_ = false; relocks_ = 0; sinceLock_ = 1e9; setWide(); }
    // The first superframe read is of a signal that lies beside the tuned centre: a stronger neighbour may have hidden the station meant. True: worth a look at
    // the centre first (tryCentre), through each width once; after that the neighbour is taken.
    bool aside(double widthHz, double cfoHz) const { return on_ && mode_ != Mode::Found && !(asideTried_ && wide()) && std::fabs(cfoHz) > 0.5 * widthHz; }
    void tryCentre() {
        if (!asideTried_) next_ = 0;
        asideTried_ = true;
        if (next_ < widths_.size()) nextWidth(); else { next_ = 0; setWide(); }
    }
    double spanHz() const { return 0.5 * widest_ + kGuardHz; }   // half of what passes while wide
    void retuned(double deltaHz) { if (mode_ == Mode::Found) centre_ -= deltaHz; }   // a small step: the signal moved by as much
    // seconds: of this block. synced: the receiver follows a signal. relocks: how often it began to. decoded: a superframe was read in this block; widthHz and cfoHz are the signal's.
    // true: the band changed.
    bool tick(double seconds, bool synced, uint64_t relocks, bool decoded, double widthHz, double cfoHz) {
        if (!on_) return false;
        since_ += seconds;
        sinceLock_ = relocks != relocks_ ? 0 : sinceLock_ + seconds;
        relocks_ = relocks;
        if (decoded) {
            since_ = 0;
            const double half = 0.5 * widthHz + kMarginHz;
            if (mode_ == Mode::Found && half == half_ && std::fabs(cfoHz - centre_) < kRecentreHz) return false;
            if (std::fabs(cfoHz) <= 0.5 * widthHz) asideTried_ = false;
            mode_ = Mode::Found; next_ = 0; half_ = half; centre_ = cfoHz;
            return true;
        }
        if (mode_ == Mode::Found) {
            if (since_ < lostAfter_) return false;
            setWide();   // gone, or the sender changed to a wider level
            return true;
        }
        // Followed but cut off: the preamble of a wider level came through a narrow band. (Only a signal on the tuned centre.)
        const double need = 0.5 * widthHz + kMarginHz;
        if (mode_ == Mode::Try && synced && half_ < need - 1 && std::fabs(cfoHz) <= 0.5 * widthHz) { half_ = need; centre_ = cfoHz; since_ = 0; return true; }
        if (since_ < (wide() ? wideFor_ : kTrySeconds) || ((synced || sinceLock_ < frame_ + 0.3) && since_ < (wide() ? wideFor_ : kTrySeconds) + 2 * frame_)) return false;   // a signal just found gets the time to decode
        if (next_ >= widths_.size()) { next_ = 0; setWide(); return true; }
        nextWidth();
        return true;
    }

private:
    enum class Mode { Wide, Try, Found };
    void nextWidth() { mode_ = Mode::Try; since_ = 0; centre_ = 0; half_ = 0.5 * widths_[next_++] + kMarginHz; }
    void setWide() { mode_ = Mode::Wide; since_ = 0; centre_ = 0; half_ = 0.5 * widest_ + kGuardHz; }
    bool on_ = false, asideTried_ = false;
    Mode mode_ = Mode::Wide;
    std::vector<double> widths_;
    size_t next_ = 0;
    double widest_ = 0, centre_ = 0, half_ = 0, since_ = 0, lostAfter_ = 3, wideFor_ = 3, frame_ = 1.36, sinceLock_ = 1e9;
    uint64_t relocks_ = 0;
};

// What the receiver says of a signal it cannot decode, kept for the window: the receiver itself forgets it after three frames.
class FormatWatch {
public:
    bool newer() const { return newer_; }
    int neededRate() const { return tooWide_; }   // this radio is too slow for the station, which needs this rate (0: none)
    void clear() { newer_ = false; tooWide_ = 0; }   // a lock, a reset, another station
    // wide: the channel filter passes everything; through a narrow one a part of another signal can look like an unknown format. Returns the rate to open the
    // receiver at, 0: as it is.
    int tick(bool newerFormat, int needsSampleRate, bool wide, bool decoded, double inputRate) {
        if (decoded) { clear(); return 0; }
        if (!wide) return 0;
        if (newerFormat) newer_ = true;
        if (needsSampleRate <= 0) return 0;
        if (inputRate >= needsSampleRate * 0.999) return needsSampleRate;
        tooWide_ = needsSampleRate;
        return 0;
    }

private:
    bool newer_ = false;
    int tooWide_ = 0;
};

}  // namespace kaalapp
