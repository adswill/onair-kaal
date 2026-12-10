// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The sound processing of a radio station, at 48 kHz: BroadcastSound evens out the loudness (slow gain, three band compressor, peak limiter);
// TalkOver mixes the presenter's microphone in and dips the music under it.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace kaalapp {

class BroadcastSound {
public:
    // interleaved, 1 or 2 channels, processed in place; the state carries over between calls. The output is kLookahead samples late.
    void process(float* x, size_t frames, int ch) {
        if (ch < 1 || ch > 2) return;
        for (size_t i = 0; i < frames; i++) {
            float in[2] = {x[i * ch], x[i * ch + ch - 1]};
            // 1. slow gain towards the target loudness; it holds still in pauses, so silence is not pumped up
            const float p = 0.5f * (in[0] * in[0] + in[1] * in[1]);
            power_ += (p - power_) * (p > power_ ? 1.f / 4800 : 1.f / 48000);
            if (power_ > 1e-5f) {
                const float want = std::clamp(kTargetRms / std::sqrt(power_), 0.25f, 6.f);
                gain_ += (want - gain_) * (want < gain_ ? 1.f / 9600 : 1.f / 96000);
            }
            // 2. three bands, each compressed on its own; the bands add back up to the input exactly
            float band[3][2];
            for (int c = 0; c < 2; c++) {
                const float v = in[c] * gain_;
                lo_[c][0] += (v - lo_[c][0]) * kLowA;  lo_[c][1] += (lo_[c][0] - lo_[c][1]) * kLowA;
                hi_[c][0] += (v - hi_[c][0]) * kHighA; hi_[c][1] += (hi_[c][0] - hi_[c][1]) * kHighA;
                band[0][c] = lo_[c][1];
                band[2][c] = v - hi_[c][1];
                band[1][c] = v - band[0][c] - band[2][c];
            }
            float out[2] = {0, 0};
            static const float threshold[3] = {0.16f, 0.12f, 0.05f}, makeup[3] = {1.25f, 1.2f, 1.35f};
            for (int b = 0; b < 3; b++) {
                const float level = std::max(std::fabs(band[b][0]), std::fabs(band[b][1]));
                env_[b] += (level - env_[b]) * (level > env_[b] ? 1.f / 240 : 1.f / 7200);   // 5 ms up, 150 ms down
                const float g = makeup[b] * (env_[b] > threshold[b] ? std::pow(env_[b] / threshold[b], -0.6f) : 1.f);   // 2.5 : 1
                out[0] += band[b][0] * g;
                out[1] += band[b][1] * g;
            }
            // 3. limiter: the gain is down before a peak comes out of the short delay line
            const float peak = std::max(std::fabs(out[0]), std::fabs(out[1]));
            const float need = peak > kCeiling ? kCeiling / peak : 1.f;
            const float old[2] = {delay_[at_][0], delay_[at_][1]};
            delay_[at_][0] = out[0]; delay_[at_][1] = out[1];
            needs_[at_] = need;
            at_ = (at_ + 1) % kLookahead;
            if (need < limit_) limit_ += (need - limit_) / 16; else limit_ += (1.f - limit_) / 4800;
            const float g = std::min(limit_, 1.f);
            for (int c = 0; c < ch; c++) x[i * ch + c] = std::clamp(old[c] * g, -kCeiling, kCeiling);
        }
    }
    static constexpr int kLookahead = 96;   // 2 ms
    static constexpr float kCeiling = 0.89f, kTargetRms = 0.14f;

private:
    static constexpr float kLowA = 0.0195f, kHighA = 0.408f;   // one pole coefficients for 150 Hz and 4 kHz
    float power_ = 0, gain_ = 1, limit_ = 1;
    float lo_[2][2] = {}, hi_[2][2] = {}, env_[3] = {};
    float delay_[kLookahead][2] = {}, needs_[kLookahead] = {};
    int at_ = 0;
};

class TalkOver {
public:
    // music: interleaved, `ch` channels; mic: interleaved stereo, the same number of frames. While `talking` the music dips by 14 dB and
    // the microphone comes in; both fade, so nothing clicks.
    void mix(float* music, const float* mic, size_t frames, int ch, bool talking) {
        for (size_t i = 0; i < frames; i++) {
            const float t = talking ? 1.f : 0.f;
            open_ += std::clamp(t - open_, -1.f / 24000, 1.f / 2400);   // the mic opens in 50 ms; closing and the music coming back take 0.5 s
            const float duck = 1.f - open_ * (1.f - kDuck);
            for (int c = 0; c < ch; c++) {
                const float voice = ch == 1 ? 0.5f * (mic[i * 2] + mic[i * 2 + 1]) : mic[i * 2 + c];
                music[i * ch + c] = std::clamp(music[i * ch + c] * duck + voice * open_, -1.f, 1.f);
            }
        }
    }
    static constexpr float kDuck = 0.2f;

private:
    float open_ = 0;
};

}  // namespace kaalapp
