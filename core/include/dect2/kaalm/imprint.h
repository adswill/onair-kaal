// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Imprint: a few letters that show up on any waterfall. The carriers that fall inside a letter are sent a little weaker for a moment; the
// reference tones are weakened with them, so a receiver sees it as a gentle, slow change of the channel.
#pragma once
#include <string>

namespace dect2::kaalm {

constexpr int kImprintMaxChars = 10;
constexpr double kImprintMinWidthHz = 9000;   // narrower signals have no room for letters

// How the letters look. The defaults are every KAAL-M signal's (shallow and slow, about 0.4 dB of range); a sender that wants them bold
// (KAAL-FM's sideband blocks) passes its own: deeper, shorter and more often, at the cost of some margin.
struct ImprintStyle {
    float dip = 0.75f;          // amplitude inside a letter (0.75: -2.5 dB)
    double rowSeconds = 0.55;   // one of the seven rows
    double period = 10.0;       // the text comes round this often
    double start = 1.0;         // seconds into each period the text begins
    double colRamp = 0.6;       // the soft edge of a letter, of a column (across) and of a row (in time): the part of a cell it takes
    double rowRamp = 0.5;
};

// Upper-cased, only the characters the font has (A-Z 0-9 space - . / !), cut to kImprintMaxChars.
std::string imprintClean(const std::string& text);
// Amplitude (style.dip .. 1) for a carrier at `across` (0 = lowest, 1 = highest) at time `seconds` since the broadcast began.
float imprintGain(const std::string& cleanText, float across, double seconds, const ImprintStyle& style = ImprintStyle());

}  // namespace dect2::kaalm
