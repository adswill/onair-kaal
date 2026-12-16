// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Between a digital receiver and the speaker. The sound comes in bursts (a superframe of 2.4 s at once); playing each burst the moment it comes
// leaves nothing for one that is late, and a sound card that runs a little faster than the sender runs dry again and again. So a reserve is kept:
// silence goes in front of the first burst (and of the first one after a break), and the sound is played up to 0.05 % faster or slower, which
// cannot be heard, to hold the reserve. Every break makes the reserve longer: a computer or a network that needs more gets more.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace kaalapp {

class SoundReserve {
public:
    static constexpr double kFirst = 0.4, kMost = 2.0;   // seconds kept
    static constexpr double kMaxTrim = 0.0005;
    static constexpr double kNear = 0.1, kSpare = 0.6;   // seconds too little and too much that are left alone (the speaker's queue holds 5.4 s)
    static constexpr double kSteerEvery = 10.0;          // seconds of sound between two corrections, and at least three bursts

    // A burst of `frames` is about to be written and `queued` frames still wait for the speaker. Gives the frames of silence to write first.
    int before(int queued, size_t frames) {
        if (queued <= 0) {
            if (started_) { breaks_++; want_ = std::min(kMost, want_ * 1.5); }
            started_ = true;
            trim_ = 0; least_ = 1e9; since_ = 0; bursts_ = 0;
            return (int)std::lround(want_ * 48000);
        }
        least_ = std::min(least_, queued / 48000.0);
        since_ += (double)frames / 48000.0;
        if (++bursts_ >= 3 && since_ >= kSteerEvery) {
            const double off = least_ - want_, over = off > kSpare ? off - kSpare : off < -kNear ? off + kNear : 0;
            trim_ = std::max(-kMaxTrim, std::min(kMaxTrim, over * 0.005));   // near enough: the sound stays as it is
            least_ = 1e9; since_ = 0; bursts_ = 0;
        }
        return 0;
    }
    // The sound itself, a little faster or slower (interleaved stereo, appended to out). Unchanged but for a delay of 33 frames while trim() is 0.
    void process(const float* x, size_t frames, std::vector<float>& out) {
        if (hist_.empty()) hist_.assign(2 * kTaps, 0.f);
        hist_.insert(hist_.end(), x, x + 2 * frames);
        const size_t have = hist_.size() / 2;
        const double step = 1.0 + trim_;
        size_t at = 0;
        out.reserve(out.size() + 2 * frames + 8);
        while (at + (size_t)kTaps < have) {
            const float* h = hist_.data() + 2 * at;
            if (pos_ == 0 && trim_ == 0) { out.push_back(h[kTaps - 2]); out.push_back(h[kTaps - 1]); }   // the frame kTaps / 2 - 1
            else {
                const double p = pos_ * kPhases;
                const int i = (int)p;
                const float f = (float)(p - i);
                const float* a = table().data() + (size_t)i * kTaps; const float* b = a + kTaps;
                float l = 0, r = 0;
                for (int k = 0; k < kTaps; k++) { const float c = a[k] + f * (b[k] - a[k]); l += c * h[2 * k]; r += c * h[2 * k + 1]; }
                out.push_back(l); out.push_back(r);
            }
            pos_ += step;
            const size_t whole = (size_t)pos_;
            at += whole; pos_ -= (double)whole;
        }
        hist_.erase(hist_.begin(), hist_.begin() + (long)(2 * std::min(at, have)));
    }
    // Frames given to process() that have not come out yet, and the frames of input that n frames of output were made of.
    size_t inside() const { return hist_.empty() ? 0 : hist_.size() / 2 - kBefore; }
    size_t madeOf(size_t n) const { return (size_t)std::lround((double)n * (1 + trim_)); }
    // The newest sound was taken back from the speaker, with what is still inside: other sound follows. x: the frames before it.
    void goOnAfter(const float* x, size_t frames) {
        const size_t n = std::min(frames, (size_t)kBefore);
        hist_.assign(2 * (kBefore - n), 0.f);
        hist_.insert(hist_.end(), x + 2 * (frames - n), x + 2 * frames);
    }
    void restart() { const uint64_t b = breaks_; *this = SoundReserve(); breaks_ = b; }   // another station
    uint64_t breaks() const { return breaks_; }
    double trim() const { return trim_; }
    double reserve() const { return want_; }

private:
    static constexpr int kTaps = 64, kPhases = 128, kBefore = kTaps / 2 - 1;   // the filter sees this many frames before the one it makes
    // windowed sinc, one row per fraction of a frame; flat to 20 kHz
    static const std::vector<float>& table() {
        static const std::vector<float> t = [] {
            std::vector<float> v((size_t)(kPhases + 2) * kTaps);
            for (int p = 0; p <= kPhases + 1; p++) {
                double sum = 0;
                for (int k = 0; k < kTaps; k++) {
                    const double d = k - (kTaps / 2 - 1) - (double)p / kPhases, w = d / (kTaps / 2);
                    const double s = std::fabs(d) < 1e-9 ? 1 : std::sin(3.14159265358979 * 0.94 * d) / (3.14159265358979 * 0.94 * d);
                    const double c = std::fabs(w) >= 1 ? 0 : s * (0.42 + 0.5 * std::cos(3.14159265358979 * w) + 0.08 * std::cos(2 * 3.14159265358979 * w));
                    v[(size_t)p * kTaps + (size_t)k] = (float)c;
                    sum += c;
                }
                for (int k = 0; k < kTaps; k++) v[(size_t)p * kTaps + (size_t)k] = (float)(v[(size_t)p * kTaps + (size_t)k] / sum);
            }
            return v;
        }();
        return t;
    }
    double want_ = kFirst, trim_ = 0, least_ = 1e9, since_ = 0, pos_ = 0;
    int bursts_ = 0;
    bool started_ = false;
    uint64_t breaks_ = 0;
    std::vector<float> hist_;
};

}  // namespace kaalapp
