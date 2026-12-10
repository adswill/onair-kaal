// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#include "dect2/kaalm/kava_codec.h"

#include <cmath>

namespace dect2 {
namespace kaalm {
namespace {
const double kPi = 3.14159265358979323846;
}  // namespace

Resampler::Resampler(int inRate, int outRate) : in_(inRate), out_(outRate) {
    fc_ = (outRate < inRate ? double(outRate) / inRate : 1.0) * 0.94;
    half_ = (int)std::ceil(14.0 / fc_);
    const int res = 128;
    table_.resize((size_t)2 * half_ * res + 2);
    for (size_t i = 0; i < table_.size(); i++) {
        const double d = (double)i / res - half_, x = d / half_;
        const double sinc = d == 0 ? 1.0 : std::sin(kPi * fc_ * d) / (kPi * fc_ * d);
        const double win = std::fabs(x) >= 1 ? 0.0 : 0.42 + 0.5 * std::cos(kPi * x) + 0.08 * std::cos(2 * kPi * x);
        table_[i] = fc_ * sinc * win;
    }
}

void Resampler::run(std::vector<double>& out, bool final) {
    const int res = 128;
    for (;;) {
        const long long num = m_ * in_, i0 = num / out_;
        if (final ? num >= total_ * out_ : i0 + half_ >= base_ + (long long)hist_.size()) break;
        const double frac = double(num % out_) / out_;
        double acc = 0;
        for (long long i = i0 - half_ + 1; i <= i0 + half_; i++) {
            const long long hi = i - base_;
            if (hi < 0 || hi >= (long long)hist_.size()) continue;
            const double pos = (i - i0 - frac + half_) * res;
            const size_t ip = (size_t)pos;
            const double f = pos - ip;
            acc += hist_[hi] * (table_[ip] * (1 - f) + table_[ip + 1] * f);
        }
        out.push_back(acc);
        m_++;
    }
    const long long keep = (m_ * in_) / out_ - half_ - 1;
    if (keep > base_ + 4096 && keep - base_ < (long long)hist_.size()) {
        hist_.erase(hist_.begin(), hist_.begin() + (keep - base_));
        base_ = keep;
    }
}

void Resampler::process(const double* in, size_t n, std::vector<double>& out) {
    hist_.insert(hist_.end(), in, in + n);
    total_ += (long long)n;
    run(out, false);
}

void Resampler::flush(std::vector<double>& out) {
    hist_.insert(hist_.end(), (size_t)half_ + 2, 0.0);
    run(out, true);
}

}  // namespace kaalm
}  // namespace dect2
