// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#include "echo_place.h"
#include <algorithm>
#include <cmath>

namespace dect2::kaalm {
namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double kKeep = 0.9;        // of the memory per frame: a path that fades for some ten frames is not forgotten
constexpr double kFollow = 0.5;      // of a measured movement, taken over by the memory
constexpr double kWeakest = 0.01;    // a path, part of the strongest
constexpr double kHarmless = 1e-4;   // power of other symbols that no constellation notices
constexpr int kMostMove = 24;        // samples at 48 kHz that the paths are looked for around their place
double fade(double x) { const double s = std::sin(0.5 * kPi * std::clamp(x, 0.0, 1.0)); return s * s; }
}  // namespace

std::vector<EchoPath> echoPaths(const std::vector<std::complex<double>>& products, double turn) {
    std::vector<EchoPath> paths;
    const int n = 128;
    const double grid = 2 * kPi / turn / n;
    std::vector<double> p((size_t)n);
    for (int i = 0; i < n; i++) {
        p[(size_t)i] = products[0].real();
        for (size_t m = 1; m < products.size(); m++) p[(size_t)i] += 2 * (products[m] * std::polar(1.0, turn * (double)m * (i - n / 2) * grid)).real();
    }
    std::vector<double> sorted = p;
    std::nth_element(sorted.begin(), sorted.begin() + n / 4, sorted.end());
    const double noise = std::max(sorted[(size_t)n / 4], 0.0), top = *std::max_element(p.begin(), p.end()) - noise;
    for (int i = 0; i < n; i++) {
        const double l = p[(size_t)((i + n - 1) % n)], v = p[(size_t)i], r = p[(size_t)((i + 1) % n)];
        if (v < l || v <= r || v - noise < std::max(kWeakest * top, noise)) continue;
        paths.push_back({(i - n / 2 + 0.5 * (l - r) / (l - 2 * v + r)) * grid, v - noise});
    }
    return paths;
}

EchoPlace::EchoPlace(const OfdmConfig& c) : cp_(c.cpLen) {
    const int step = c.pilotDx / c.pilotDy;
    turn_ = 2 * kPi * step / c.fftSize;
    span_ = c.fftSize / step;
    // The sender's symbols fade into each other around their joins (OfdmConfig::wolaLen), so the prefix is clean only from the end of one fade to the start of the next.
    const int before = c.wolaLen ? c.wolaLen : c.taperTail, after = c.wolaLen ? c.wolaHead : c.taperHead, P = c.fftSize + c.cpLen, from = -2 * cp_;
    auto other = [&](int j) {   // sample j of a symbol: power that is not its own, and what it lacks of its own
        const double in = before + after ? fade((j + before + 0.5) / (before + after)) : j >= 0, out = before + after ? fade((j - P + before + 0.5) / (before + after)) : j >= P;
        return 2 * ((1 - in) * (1 - in) + out * out) / c.fftSize;
    };
    double s = 0;
    for (int j = from; j < from + c.fftSize; j++) s += other(j);
    for (int x = from; x <= 3 * cp_; x++) { lost_.push_back(s); s += other(x + c.fftSize) - other(x); }
}

void EchoPlace::shift(Sums& s, double later) const {
    for (size_t m = 1; m < s.size(); m++) s[m] *= std::polar(1.0, -turn_ * (double)m * later);
}

double EchoPlace::add(const std::vector<std::complex<float>>& echoes, double early) {
    if (echoes.empty() || span_ < 3 * cp_ / 2) { clear(); return 0; }
    Sums now(echoes.begin(), echoes.end());
    shift(now, -early);
    double error = 0;
    if (sum_.size() != now.size()) sum_ = std::move(now);
    else {
        auto alike = [&](double by) {   // of the echoes now and the remembered ones that much later
            double v = 0;
            for (size_t m = 1; m < now.size(); m++) v += (now[m] * std::conj(sum_[m]) * std::polar(1.0, turn_ * (double)m * by)).real();
            return v;
        };
        const double unit = cp_ / 128.0;
        int best = 0;
        double top = alike(0);
        for (int i = -kMostMove; i <= kMostMove; i++) { const double v = alike(i * unit); if (v > top) { top = v; best = i; } }
        const double a = alike((best - 1) * unit), b = alike((best + 1) * unit), bend = a - 2 * top + b;
        error = (best + (bend < 0 ? std::clamp(0.5 * (a - b) / bend, -0.5, 0.5) : 0)) * unit;
        shift(sum_, kFollow * error);
        for (size_t m = 0; m < now.size(); m++) sum_[m] = sum_[m] * kKeep + now[m];
    }
    paths_ = echoPaths(sum_, turn_);
    return error;
}

double EchoPlace::cost(double move) const {
    double bad = 0, all = 0;
    for (const EchoPath& p : paths_) {
        const double x = cp_ / 4 - p.at + move;   // where in this path's symbol the window starts
        bad += p.power * lost_[(size_t)std::clamp((int)std::lround(x) + 2 * cp_, 0, (int)lost_.size() - 1)];
        all += p.power;
    }
    return all > 0 ? bad / all : 0;
}

double EchoPlace::move(double wish) const {
    double best = wish, least = cost(wish);
    for (int i = 1; i <= 2 * cp_ && least > kHarmless; i++)
        for (double s : {wish - i, wish + i}) { const double v = cost(s); if (v < least) { least = v; best = s; } }
    return best;
}

}  // namespace dect2::kaalm
