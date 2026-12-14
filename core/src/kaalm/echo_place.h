// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Where the echoes of a KAAL-M signal lie, and from it where the receiver's FFT window goes and how the sender's clock drifts.
// A path must arrive early enough for its symbol to have begun and late enough for its next one not to have: only then no other symbol is heard in the window.
// The mean delay of one frame (OfdmFrame::timingSamples) jumps from path to path as they fade; the paths remembered over some ten frames do not.
#pragma once
#include "dect2/kaalm/ofdm.h"
#include <complex>
#include <vector>

namespace dect2::kaalm {

constexpr int kEchoLags = 64;   // products at most: a path is then two of the 128 places wide that echoPaths looks at
struct EchoPath { double at, power; };   // samples of delay
// The paths in the products of reference tones 0, 1, .. steps apart (OfdmFrame::echoes); turn: of one step per sample of delay. Delays within half a turn of 0.
std::vector<EchoPath> echoPaths(const std::vector<std::complex<double>>& products, double turn);

class EchoPlace {
public:
    explicit EchoPlace(const OfdmConfig& c);
    void clear() { sum_.clear(); paths_.clear(); }
    // A frame's echoes (OfdmFrame::echoes), measured from a start that was `early` samples before the tracker's place. Gives how far the known paths moved since
    // the tracker's prediction: the error of its clock, without jumps.
    double add(const std::vector<std::complex<float>>& echoes, double early);
    bool several() const { return paths_.size() > 1; }
    // How far the tracker's place must move: by `wish` when no path suffers there, otherwise as near to it as possible.
    double move(double wish) const;
    void moved(double by) { shift(sum_, -by); for (EchoPath& p : paths_) p.at -= by; }   // the tracker's place did
private:
    using Sums = std::vector<std::complex<double>>;
    void shift(Sums& s, double later) const;
    double cost(double move) const;      // power of other symbols in the window, part of the signal's
    double turn_;                        // of a step of the reference tones' grid per sample of delay
    int cp_, span_;                      // prefix, and the range of delays the grid can tell apart
    std::vector<double> lost_;           // by window start in its symbol, from -2 cp
    Sums sum_;                           // remembered echoes: products of reference tones 0, 1, .. steps apart
    std::vector<EchoPath> paths_;         // after the tracker's place
};

}  // namespace dect2::kaalm
