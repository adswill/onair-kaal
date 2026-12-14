// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The channel of one KAAL-M frame from its reference tones: the most likely one for a given rate of change and spread of echoes. How fast the channel
// changes, how far its echoes spread and how strong the noise is are taken from the reference tones themselves (the most likely of a set of values), so a
// steady channel is averaged over the whole frame and a fast one is followed.
#pragma once
#include "echo_place.h"
#include <complex>
#include <cstdint>
#include <vector>

namespace dect2::kaalm {

struct ChannelKnot { int t; std::complex<float> h; float b; };   // a reference tone: symbol (0 = preamble), channel there, amplitude it was sent with

struct ChannelFit {
    std::vector<std::vector<std::complex<float>>> H;   // [t][k], t = 0..T: the channel in the middle of the symbol
    std::vector<std::vector<std::complex<float>>> dH;  // its change per symbol length
    double error = 0;      // expected squared error of H
    double noise = 0;      // noise power of a cell
    double rate = 0;       // of the change: standard deviation of the Doppler spread, in turns per symbol
    // H and dH from the channel seen at some cells, y, with weights w (the power a cell was sent with; 0 = not known)
    void solve(const std::vector<std::vector<std::complex<float>>>& y, const std::vector<std::vector<float>>& w);

    int K = 0, T = 0, rf = 0, rt = 0;
    double power = 0, freedom = 0;
    std::vector<std::complex<float>> Bf, Bt, z;
};

// knots[k]: of carrier k in rising t, without the common phase drift and timing slope. Carriers with fewer than two do not count, nor those in skip.
// turnsPerMs: carrier spacing in kHz. paths: where the echoes seem to lie, in ms; believed when that is more likely than one spread of delays. False: too few reference tones. Gives everything but H, dH and error: solve() does.
bool fitChannel(const std::vector<std::vector<ChannelKnot>>& knots, const std::vector<uint8_t>& skip, int T, double turnsPerMs, const std::vector<EchoPath>& paths, ChannelFit& out);

}  // namespace dect2::kaalm
