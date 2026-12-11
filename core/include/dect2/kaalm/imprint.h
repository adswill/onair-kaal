// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Imprint: a few letters that show up on any waterfall. The carriers that fall inside a letter are sent a little weaker for a moment; the
// reference tones are weakened with them, so a receiver sees it as a gentle, slow change of the channel.
#pragma once
#include <string>

namespace dect2::kaalm {

constexpr int kImprintMaxChars = 10;
constexpr double kImprintMinWidthHz = 9000;   // narrower signals have no room for letters

// Upper-cased, only the characters the font has (A-Z 0-9 space - . / !), cut to kImprintMaxChars.
std::string imprintClean(const std::string& text);
// Amplitude (kImprintDip .. 1) for a carrier at `across` (0 = lowest, 1 = highest) at time `seconds` since the broadcast began.
float imprintGain(const std::string& cleanText, float across, double seconds);

}  // namespace dect2::kaalm
