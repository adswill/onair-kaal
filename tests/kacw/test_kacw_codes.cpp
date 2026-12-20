// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KACW codes and keyed transmitters: the Ear table is pinned (people learn it), Morse is standard, timing words, width.
#include "dect2/kacw/kacw.h"
#include "../common/test_util.h"
using namespace dect2::kacw;

int main() {
    CHECK(std::string(morseOf('Q')) == "--.-" && fromMorse(".-") == 'A' && !morseOf('#'), "morse table");
    CHECK(earOf('E') == "d" && earOf('T') == "t" && earOf('A') == "D" && earOf('O') == "T" && earOf('I') == "dd" && earOf('Z') == "DT" && earOf('-') == "tDt", "ear table moved");
    for (const auto& e : earTable()) CHECK(fromEar(e.second) == e.first, "ear table not one to one at %c", e.first);
    CHECK(earTable().size() == 42, "ear table size");
    const Gaps g = gaps({20, 0});
    CHECK(std::abs(g.unit - 0.06) < 1e-9 && std::abs(g.letter - 0.18) < 1e-9 && std::abs(g.word - 0.42) < 1e-9, "gaps");
    const Gaps f = gaps({20, 10});
    CHECK(f.letter > g.letter && f.word > g.word && std::abs(f.unit - 0.06) < 1e-9, "farnsworth");
    // PARIS at 20 WPM is 2.4 s with its word gap: 50 units
    CHECK(std::abs(morseSeconds("PARIS PARIS", {20, 0}) - (2 * 43 + 7) * 0.06) < 1e-6, "PARIS length %.3f", morseSeconds("PARIS PARIS", {20, 0}));
    const std::string msg = "CQ CQ DE LY1KA";
    const double m = morseSeconds(msg, {20, 0}), e = earSeconds(msg, {20, 0});
    CHECK(e < 0.7 * m, "ear %.2f s against morse %.2f s", e, m);
    const auto y = modulateEar(msg, {});
    CHECK(std::abs((double)y.size() / kFs - e) < 0.01, "ear signal length");
    float pk = 0; for (auto v : y) pk = std::max(pk, std::abs(v));
    CHECK(pk > 0.99f && pk <= 1.001f, "peak %.3f", pk);
    const double w = occupiedHz(y);
    CHECK(w > 150 && w < 400, "ear width %.0f Hz", w);
    CHECK(cleanText("cq  de\nly1ka #") == "CQ DE LY1KA ?", "clean text");
    CHECK(editDistance("KITTEN", "SITTING") == 3, "edit distance");
    return testSummary("kacw_codes");
}
