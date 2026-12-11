// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#include "dect2/kaalm/imprint.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace dect2::kaalm {
namespace {

constexpr float kDip = 0.75f;          // amplitude inside a letter (-2.5 dB): readable on a waterfall, about 0.4 dB of range
constexpr double kRowSeconds = 0.55;   // one of the seven rows
constexpr double kPeriod = 10.0;       // the text comes round this often
constexpr float kMargin = 0.08f;       // clear space at each edge of the signal

// 5 x 7 font, one byte per row from the top, bit 4 = left
const char kChars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-./!";
const unsigned char kFont[][7] = {
    {14,17,17,31,17,17,17},{30,17,17,30,17,17,30},{14,17,16,16,16,17,14},{30,17,17,17,17,17,30},{31,16,16,30,16,16,31},
    {31,16,16,30,16,16,16},{14,17,16,23,17,17,15},{17,17,17,31,17,17,17},{14,4,4,4,4,4,14},{7,2,2,2,2,18,12},
    {17,18,20,24,20,18,17},{16,16,16,16,16,16,31},{17,27,21,21,17,17,17},{17,25,21,19,17,17,17},{14,17,17,17,17,17,14},
    {30,17,17,30,16,16,16},{14,17,17,17,21,18,13},{30,17,17,30,20,18,17},{15,16,16,14,1,1,30},{31,4,4,4,4,4,4},
    {17,17,17,17,17,17,14},{17,17,17,17,17,10,4},{17,17,17,21,21,27,17},{17,17,10,4,10,17,17},{17,17,10,4,4,4,4},
    {31,1,2,4,8,16,31},
    {14,17,19,21,25,17,14},{4,12,4,4,4,4,14},{14,17,1,2,4,8,31},{31,2,4,2,1,17,14},{2,6,10,18,31,2,2},
    {31,16,30,1,1,17,14},{6,8,16,30,17,17,14},{31,1,2,4,8,8,8},{14,17,17,14,17,17,14},{14,17,17,15,1,2,12},
    {0,0,0,31,0,0,0},{0,0,0,0,0,12,12},{1,1,2,4,8,16,16},{4,4,4,4,4,0,4},
};

// 1 inside a letter, 0 outside; column and row are whole cells
float pixel(const std::string& t, int col, int row) {
    if (col < 0 || row < 0 || row >= 7) return 0;
    const int ch = col / 6, x = col % 6;
    if (ch >= (int)t.size() || x == 5) return 0;
    const char* f = std::strchr(kChars, t[(size_t)ch]);
    if (!f || !*f) return 0;
    return (kFont[f - kChars][row] >> (4 - x)) & 1 ? 1.f : 0.f;
}

// soft step between two neighbouring cells: pos is in cells, centres at .5; the ramp takes the middle `ramp` of the way
void blend(double pos, double ramp, int& a, float& w) {
    const double p = pos - 0.5;
    a = (int)std::floor(p);
    const double f = std::clamp((p - a - 0.5) / ramp + 0.5, 0.0, 1.0);
    w = (float)(f * f * (3 - 2 * f));
}

}  // namespace

std::string imprintClean(const std::string& text) {
    std::string o;
    for (char c : text) {
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        if (c == ' ' || (c && std::strchr(kChars, c))) o += c;
        if ((int)o.size() == kImprintMaxChars) break;
    }
    while (!o.empty() && o.back() == ' ') o.pop_back();
    while (!o.empty() && o.front() == ' ') o.erase(o.begin());
    return o;
}

float imprintGain(const std::string& t, float across, double seconds) {
    if (t.empty()) return 1.f;
    const int cols = (int)t.size() * 6 - 1;
    // a short text does not stretch over the whole width: at least as wide as four letters would be
    const int span = std::max(cols, 23);
    const double col = (across - kMargin) / (1 - 2 * kMargin) * span - (span - cols) / 2.0;
    double in = std::fmod(seconds, kPeriod);
    if (in < 0) in += kPeriod;
    // a waterfall puts the newest line on top, so the bottom row goes out first
    const double row = 7 - (in - 1.0) / kRowSeconds;
    if (row < -1 || row > 8 || col < -1 || col > cols + 1) return 1.f;
    int c0, r0;
    float wc, wr;
    blend(col, 0.6, c0, wc);
    blend(row, 0.5, r0, wr);
    const float top = pixel(t, c0, r0) * (1 - wc) + pixel(t, c0 + 1, r0) * wc;
    const float bot = pixel(t, c0, r0 + 1) * (1 - wc) + pixel(t, c0 + 1, r0 + 1) * wc;
    return 1.f - (1.f - kDip) * (top * (1 - wr) + bot * wr);
}

}  // namespace dect2::kaalm
