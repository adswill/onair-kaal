// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KACW: the codes, the timing and the two keyed transmitters (Morse, Ear).
#include "dect2/kacw/kacw.h"
#include "internal.h"
#include <algorithm>
#include <cstring>
#include <map>

namespace dect2::kacw {
using namespace detail;

static const char* const kMorse[] = {   // A..Z, 0..9, . , ? / = -
    ".-", "-...", "-.-.", "-..", ".", "..-.", "--.", "....", "..", ".---", "-.-", ".-..", "--", "-.", "---", ".--.", "--.-", ".-.", "...", "-",
    "..-", "...-", ".--", "-..-", "-.--", "--..",
    "-----", ".----", "..---", "...--", "....-", ".....", "-....", "--...", "---..", "----.",
    ".-.-.-", "--..--", "..--..", "-..-.", "-...-", "-....-"};
static const char kMorseChars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.,?/=-";

const char* morseOf(char c) {
    c = (char)std::toupper((unsigned char)c);
    const char* p = c ? std::strchr(kMorseChars, c) : nullptr;
    return p ? kMorse[p - kMorseChars] : nullptr;
}
char fromMorse(const std::string& s) {
    for (size_t i = 0; i < sizeof kMorse / sizeof kMorse[0]; i++) if (s == kMorse[i]) return kMorseChars[i];
    return 0;
}

// The Ear code: every sequence of one to four elements (dot 1 unit, dash 3, one unit between), shortest in time first, handed out to the
// letters in the order of how common they are. Sequences of equal time are taken in the order d t D T for the first element, and so on.
const std::vector<std::pair<char, std::string>>& earTable() {
    static const std::vector<std::pair<char, std::string>> t = [] {
        static const char kOrder[] = "ETAOINSHRDLCUMWFGYPBVKJXQZ0123456789.,?/=-";
        const std::string el = "dtDT";
        std::vector<std::string> c;
        for (int n = 1; n <= 4; n++) {
            const int total = 1 << (2 * n);
            for (int v = 0; v < total; v++) { std::string s; for (int i = 0; i < n; i++) s += el[(v >> (2 * (n - 1 - i))) & 3]; c.push_back(s); }
        }
        auto dur = [](const std::string& s) { int d = (int)s.size() - 1; for (char e : s) d += (e == 'd' || e == 't') ? 1 : 3; return d; };
        std::stable_sort(c.begin(), c.end(), [&](const std::string& a, const std::string& b) { const int da = dur(a), db = dur(b); return da != db ? da < db : a.size() < b.size(); });
        std::vector<std::pair<char, std::string>> r;
        for (size_t i = 0; kOrder[i]; i++) r.emplace_back(kOrder[i], c[i]);
        return r;
    }();
    return t;
}
std::string earOf(char c) {
    c = (char)std::toupper((unsigned char)c);
    for (const auto& e : earTable()) if (e.first == c) return e.second;
    return "";
}
char fromEar(const std::string& s) {
    for (const auto& e : earTable()) if (e.second == s) return e.first;
    return 0;
}

Gaps gaps(const Keying& k) {
    Gaps g;
    g.unit = 1.2 / k.wpm;
    g.letter = 3 * g.unit;
    g.word = 7 * g.unit;
    if (k.farnsworth > 0 && k.farnsworth < k.wpm) {   // PARIS at the character speed takes 37.2 / c s of blips; the rest of 60 / s is gaps (19 units)
        const double all = 60.0 / k.farnsworth - 37.2 / k.wpm;
        g.letter = 3 * all / 19;
        g.word = 7 * all / 19;
    }
    return g;
}

std::string cleanText(const std::string& s) {
    std::string o;
    for (unsigned char ch : s) {
        const char c = (char)std::toupper(ch);
        if (c == ' ' || c == '\n' || c == '\t' || c == '\r') { if (!o.empty() && o.back() != ' ') o += ' '; }
        else if (morseOf(c)) o += c;
        else o += '?';
    }
    while (!o.empty() && o.back() == ' ') o.pop_back();
    return o;
}

namespace {
struct Blip { double at, len, hz; };   // seconds
// The blips of a text: pattern(c) gives the elements of a character; ear: d t D T, else . -
std::vector<Blip> plan(const std::string& text, const Keying& k, bool ear, double lowHz, double highHz, double* total) {
    const Gaps g = gaps(k);
    std::vector<Blip> b;
    double t = 0;
    bool firstWord = true;
    size_t i = 0;
    const std::string s = cleanText(text);
    while (i < s.size()) {
        size_t j = s.find(' ', i);
        if (j == std::string::npos) j = s.size();
        if (!firstWord) t += g.word;
        firstWord = false;
        for (size_t c = i; c < j; c++) {
            if (c > i) t += g.letter;
            const std::string pat = ear ? earOf(s[c]) : std::string(morseOf(s[c]) ? morseOf(s[c]) : "");
            for (size_t e = 0; e < pat.size(); e++) {
                if (e) t += g.unit;
                const char ch = pat[e];
                const bool dash = ch == '-' || ch == 'D' || ch == 'T';
                const bool high = ch == 't' || ch == 'T';
                const double len = (dash ? 3 : 1) * g.unit;
                b.push_back({t, len, high ? highHz : lowHz});
                t += len;
            }
        }
        i = j + 1;
    }
    if (total) *total = t;
    return b;
}

std::vector<cf> render(const std::vector<Blip>& blips, double total, double unit) {
    const size_t n = (size_t)std::ceil(total * kFs) + 1;
    std::vector<cf> y(n, cf(0, 0));
    const int ramp = (int)std::lround(std::max(0.002, std::min(0.006, 0.1 * unit)) * kFs);
    for (const Blip& b : blips) {
        const size_t s0 = (size_t)std::llround(b.at * kFs), len = (size_t)std::llround(b.len * kFs);
        std::complex<double> ph = std::polar(1.0, 2 * kPi * b.hz * (double)s0 / kFs), st = std::polar(1.0, 2 * kPi * b.hz / kFs);
        for (size_t i = 0; i < len && s0 + i < n; i++) {
            double a = 1;
            if ((int)i < ramp) a = 0.5 - 0.5 * std::cos(kPi * (double)i / ramp);
            else if ((int)(len - 1 - i) < ramp) a = 0.5 - 0.5 * std::cos(kPi * (double)(len - 1 - i) / ramp);
            y[s0 + i] = cf((float)(a * ph.real()), (float)(a * ph.imag()));
            ph *= st;
        }
    }
    return y;
}
}  // namespace

std::vector<cf> modulateMorse(const std::string& text, const MorseParams& p) {
    double tot = 0;
    const auto b = plan(text, p.key, false, p.toneHz, p.toneHz, &tot);
    return render(b, tot, gaps(p.key).unit);
}
std::vector<cf> modulateEar(const std::string& text, const EarParams& p) {
    double tot = 0;
    const auto b = plan(text, p.key, true, p.lowHz, p.highHz, &tot);
    return render(b, tot, gaps(p.key).unit);
}
double morseSeconds(const std::string& text, const Keying& k) { double t = 0; plan(text, k, false, 0, 0, &t); return t; }
double earSeconds(const std::string& text, const Keying& k) { double t = 0; plan(text, k, true, 0, 0, &t); return t; }

double occupiedHz(const std::vector<cf>& x, double fraction) {
    const int N = 8192;
    if (x.size() < (size_t)N) return 0;
    const Fft f(N);
    std::vector<double> psd(N, 0.0);
    std::vector<cf> buf(N);
    for (size_t o = 0; o + N <= x.size(); o += N / 2) {
        for (int i = 0; i < N; i++) buf[i] = x[o + i] * (float)(0.5 - 0.5 * std::cos(2 * kPi * i / N));
        f.forward(buf.data());
        for (int i = 0; i < N; i++) psd[i] += std::norm(buf[i]);
    }
    double all = 0;
    for (double v : psd) all += v;
    // from the lowest frequency (-fs/2) up
    std::vector<double> sh(N);
    for (int i = 0; i < N; i++) sh[i] = psd[(i + N / 2) % N];
    const double cut = all * (1 - fraction) / 2;
    double a = 0;
    int lo = 0, hi = N - 1;
    for (; lo < N; lo++) { a += sh[lo]; if (a >= cut) break; }
    a = 0;
    for (; hi > 0; hi--) { a += sh[hi]; if (a >= cut) break; }
    return (hi - lo + 1) * kFs / N;
}

size_t editDistance(const std::string& a, const std::string& b) {
    std::vector<size_t> prev(b.size() + 1), cur(b.size() + 1);
    for (size_t j = 0; j <= b.size(); j++) prev[j] = j;
    for (size_t i = 1; i <= a.size(); i++) {
        cur[0] = i;
        for (size_t j = 1; j <= b.size(); j++) cur[j] = std::min({prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + (a[i - 1] == b[j - 1] ? 0u : 1u)});
        std::swap(prev, cur);
    }
    return prev[b.size()];
}

}  // namespace dect2::kacw
