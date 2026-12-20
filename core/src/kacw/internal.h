// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KACW internals: a radix-2 FFT, and the small functions the modems share.
#pragma once
#include "dect2/kacw/kacw.h"
#include <cmath>

namespace dect2::kacw::detail {

constexpr double kPi = 3.14159265358979323846;

class Fft {
public:
    explicit Fft(int n) : n_(n), tw_(n / 2), rev_(n) {
        int lg = 0;
        while ((1 << lg) < n) lg++;
        for (int i = 0; i < n / 2; i++) tw_[i] = cf((float)std::cos(2 * kPi * i / n), (float)-std::sin(2 * kPi * i / n));
        for (int i = 0; i < n; i++) { int r = 0; for (int b = 0; b < lg; b++) if (i >> b & 1) r |= 1 << (lg - 1 - b); rev_[i] = r; }
    }
    int size() const { return n_; }
    void forward(cf* x) const {   // in place
        for (int i = 0; i < n_; i++) if (rev_[i] > i) std::swap(x[i], x[rev_[i]]);
        for (int len = 2; len <= n_; len <<= 1) {
            const int h = len / 2, st = n_ / len;
            for (int i = 0; i < n_; i += len)
                for (int k = 0; k < h; k++) {
                    const cf t = x[i + k + h] * tw_[k * st];
                    x[i + k + h] = x[i + k] - t;
                    x[i + k] += t;
                }
        }
    }
private:
    int n_;
    std::vector<cf> tw_;
    std::vector<int> rev_;
};

inline double lnI0(double x) {   // ln of the modified Bessel function I0
    if (x < 3.0) { const double q = x * x / 4; return std::log(1 + q * (1 + q / 4 * (1 + q / 9 * (1 + q / 16 * (1 + q / 25))))); }
    return x - 0.5 * std::log(2 * kPi * x) + std::log(1 + 1 / (8 * x) + 9 / (128 * x * x));
}

inline uint16_t crc16(const uint8_t* d, size_t n) {   // CCITT, start 0xFFFF
    uint16_t c = 0xFFFF;
    for (size_t i = 0; i < n; i++) {
        c ^= (uint16_t)(d[i] << 8);
        for (int b = 0; b < 8; b++) c = (c & 0x8000) ? (uint16_t)((c << 1) ^ 0x1021) : (uint16_t)(c << 1);
    }
    return c;
}

}  // namespace dect2::kacw::detail
