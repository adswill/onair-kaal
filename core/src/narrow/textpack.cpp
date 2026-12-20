// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
#include "dect2/narrow/textpack.h"
#include <cstring>
#include <map>
#include <memory>

namespace dect2::narrow {
namespace {

const char* const kCorpus =
#include "textpack_corpus.inc"
    ;

// common words, each one symbol when it stands alone between spaces
const char* const kWords[] = {"CQ", "DE", "K", "KN", "BK", "73", "TU", "R", "RST", "599", "5NN", "59", "579", "559", "589", "QRZ", "QSL", "QTH", "QSO", "QRM", "QRN", "QSB", "QRP", "QRT", "QSY", "QRV", "QRL",
                              "NAME", "TNX", "FER", "PSE", "AGN", "UR", "OM", "ES", "GL", "FB", "SK", "TEST", "HERE", "RIG", "ANT", "WX", "LOC", "SIGS", "THE", "AND", "FOR", "IS", "MY", "NIL", "VIA", "NW", "HW", "CPY", "OP", "GM", "GA", "GE", "DX", "CALL", "KAMS", "BURO", "LOTW", "KAUNAS", "VILNIUS"};
constexpr int kNumWords = (int)(sizeof(kWords) / sizeof(kWords[0]));
constexpr int kChars = 95;              // printable ASCII, 32 .. 126
constexpr int kEom = kChars, kEsc = kChars + 1, kWord0 = kChars + 2;
constexpr int kSyms = kWord0 + kNumWords;
constexpr int kStart = kSyms;           // context only
constexpr int kCtx = kSyms + 1;

int shapeOf(int s) {   // 0 start, 1 space, 2 upper, 3 digit, 4 lower, 5 punctuation / other, 6 word
    if (s == kStart) return 0;
    if (s >= kWord0) return 6;
    if (s >= kChars) return 5;
    const int c = s + 32;
    if (c == ' ') return 1;
    if (c >= 'A' && c <= 'Z') return 2;
    if (c >= '0' && c <= '9') return 3;
    if (c >= 'a' && c <= 'z') return 4;
    return 5;
}

struct Model {
    std::vector<uint32_t> c0;
    std::vector<std::vector<uint16_t>> c1, cc;
    std::map<int, std::vector<uint16_t>> c2;
    // weights of the orders (each term is at most its weight)
    static constexpr int S2 = 20000, SC = 9000, S1 = 12000, S0 = 3000;

    static std::vector<int> tokenise(const std::string& t) {
        std::vector<int> out;
        size_t i = 0;
        while (i < t.size()) {
            int best = -1; size_t bl = 0;
            if (i == 0 || t[i - 1] == ' ') {
                for (int w = 0; w < kNumWords; w++) {
                    const size_t L = std::strlen(kWords[w]);
                    if (L > bl && t.compare(i, L, kWords[w]) == 0 && (i + L == t.size() || t[i + L] == ' ')) { best = w; bl = L; }
                }
            }
            if (best >= 0) { out.push_back(kWord0 + best); i += bl; continue; }
            const unsigned char c = (unsigned char)t[i++];
            out.push_back(c >= 32 && c <= 126 ? c - 32 : -(int)c - 1);   // negative: an escaped byte
        }
        return out;
    }
    Model() {
        c0.assign((size_t)kSyms, 0);
        c1.assign((size_t)kCtx, std::vector<uint16_t>((size_t)kSyms, 0));
        cc.assign((size_t)(7 * kCtx), std::vector<uint16_t>((size_t)kSyms, 0));
        const std::string all = kCorpus;
        size_t at = 0;
        while (at < all.size()) {
            size_t e = all.find('\n', at);
            if (e == std::string::npos) e = all.size();
            if (e > at) {
                std::vector<int> t = tokenise(all.substr(at, e - at));
                t.push_back(kEom);
                int p1 = kStart, p2 = kStart;
                for (int s : t) {
                    if (s < 0) s = kEsc;
                    c0[(size_t)s]++;
                    if (c1[(size_t)p1][(size_t)s] < 60000) c1[(size_t)p1][(size_t)s]++;
                    auto& v2 = c2[p2 * kCtx + p1];
                    if (v2.empty()) v2.assign((size_t)kSyms, 0);
                    if (v2[(size_t)s] < 60000) v2[(size_t)s]++;
                    if (cc[(size_t)(shapeOf(p2) * kCtx + p1)][(size_t)s] < 60000) cc[(size_t)(shapeOf(p2) * kCtx + p1)][(size_t)s]++;
                    p2 = p1; p1 = s;
                }
            }
            at = e + 1;
        }
    }
    // frequencies of every symbol in this context; returns the total
    uint32_t freqs(int p2, int p1, uint32_t* f) const {
        const auto it = c2.find(p2 * kCtx + p1);
        const std::vector<uint16_t>* v2 = it == c2.end() ? nullptr : &it->second;
        const std::vector<uint16_t>& v1 = c1[(size_t)p1];
        const std::vector<uint16_t>& vc = cc[(size_t)(shapeOf(p2) * kCtx + p1)];
        uint64_t t2 = 0, t1 = 0, tc = 0, t0 = 0;
        for (int s = 0; s < kSyms; s++) { if (v2) t2 += (*v2)[(size_t)s]; t1 += v1[(size_t)s]; tc += vc[(size_t)s]; t0 += c0[(size_t)s]; }
        uint32_t tot = 0;
        for (int s = 0; s < kSyms; s++) {
            uint64_t v = 2;
            if (v2) v += (uint64_t)(*v2)[(size_t)s] * S2 / (t2 + 3);
            v += (uint64_t)vc[(size_t)s] * SC / (tc + 4);
            v += (uint64_t)v1[(size_t)s] * S1 / (t1 + 5);
            v += (uint64_t)c0[(size_t)s] * S0 / (t0 + 12);
            f[s] = (uint32_t)v; tot += (uint32_t)v;
        }
        return tot;
    }
};
const Model& model() { static const Model m; return m; }

struct Enc {
    uint64_t low = 0; uint32_t range = 0xFFFFFFFFu; uint8_t cache = 0; uint64_t cacheSize = 1;
    std::vector<uint8_t> out;
    void shiftLow() {
        if ((uint32_t)low < 0xFF000000u || (low >> 32) != 0) {
            const uint8_t carry = (uint8_t)(low >> 32);
            uint8_t t = cache;
            do { out.push_back((uint8_t)(t + carry)); t = 0xFF; } while (--cacheSize);
            cache = (uint8_t)(low >> 24);
        }
        cacheSize++;
        low = (low & 0x00FFFFFFu) << 8;
    }
    void put(uint32_t cum, uint32_t f, uint32_t tot) {
        const uint32_t r = range / tot;
        low += (uint64_t)r * cum;
        range = r * f;
        while (range < (1u << 24)) { range <<= 8; shiftLow(); }
    }
    std::vector<uint8_t> finish() {
        // the value in [low, low + range) with the most trailing zero bits
        for (int b = 32; b >= 0; b--) {
            const uint64_t mask = (1ull << b) - 1, v = (low + mask) & ~mask;
            if (v <= low + range - 1) { low = v; break; }
        }
        for (int i = 0; i < 5; i++) shiftLow();
        std::vector<uint8_t> r(out.begin() + 1, out.end());   // the first byte is always 0
        while (!r.empty() && r.back() == 0) r.pop_back();
        return r;
    }
};
struct Dec {
    const std::vector<uint8_t>& in; size_t at = 0;
    uint32_t code = 0, range = 0xFFFFFFFFu;
    explicit Dec(const std::vector<uint8_t>& v) : in(v) { for (int i = 0; i < 4; i++) code = (code << 8) | next(); }
    uint8_t next() { return at < in.size() ? in[at++] : (at++, (uint8_t)0); }
    uint32_t target(uint32_t tot) { r_ = range / tot; const uint32_t v = code / r_; return v >= tot ? tot - 1 : v; }
    void take(uint32_t cum, uint32_t f) {
        code -= r_ * cum; range = r_ * f;
        while (range < (1u << 24)) { range <<= 8; code = (code << 8) | next(); }
    }
    uint32_t r_ = 1;
};
constexpr uint32_t kRawFlag = 1, kRawTotal = 32;   // the first symbol: 1 in 32 for plain bytes
}  // namespace

std::vector<uint8_t> packText(const std::string& text) {
    const Model& M = model();
    auto plain = [&]() {
        Enc e;
        e.put(kRawTotal - kRawFlag, kRawFlag, kRawTotal);
        for (unsigned char c : text) e.put(c, 1, 257);
        e.put(256, 1, 257);
        return e.finish();
    };
    Enc e;
    e.put(0, kRawTotal - kRawFlag, kRawTotal);
    int p1 = kStart, p2 = kStart;
    std::vector<uint32_t> f((size_t)kSyms);
    auto sym = [&](int s) {
        const uint32_t tot = M.freqs(p2, p1, f.data());
        uint32_t cum = 0;
        for (int i = 0; i < s; i++) cum += f[(size_t)i];
        e.put(cum, f[(size_t)s], tot);
        p2 = p1; p1 = s;
    };
    for (int s : Model::tokenise(text)) {
        if (s < 0) { sym(kEsc); const int c = -s - 1; e.put((uint32_t)c, 1, 256); }
        else sym(s);
    }
    sym(kEom);
    std::vector<uint8_t> a = e.finish(), b = plain();
    return b.size() < a.size() ? b : a;
}

bool unpackText(const std::vector<uint8_t>& packed, std::string& text) {
    text.clear();
    const Model& M = model();
    Dec d(packed);
    const uint32_t first = d.target(kRawTotal);
    if (first >= kRawTotal - kRawFlag) {
        d.take(kRawTotal - kRawFlag, kRawFlag);
        for (int guard = 0; guard < 100000; guard++) {
            const uint32_t v = d.target(257);
            d.take(v, 1);
            if (v == 256) return true;
            text.push_back((char)v);
        }
        return false;
    }
    d.take(0, kRawTotal - kRawFlag);
    int p1 = kStart, p2 = kStart;
    std::vector<uint32_t> f((size_t)kSyms);
    for (int guard = 0; guard < 100000; guard++) {
        const uint32_t tot = M.freqs(p2, p1, f.data());
        const uint32_t v = d.target(tot);
        uint32_t cum = 0; int s = 0;
        while (s < kSyms - 1 && cum + f[(size_t)s] <= v) cum += f[(size_t)s++];
        d.take(cum, f[(size_t)s]);
        if (s == kEom) return true;
        if (s == kEsc) {
            const uint32_t c = d.target(256);
            d.take(c, 1);
            text.push_back((char)c);
        } else if (s >= kWord0) text += kWords[s - kWord0];
        else text.push_back((char)(s + 32));
        // a word symbol only stands alone between spaces: nothing to check here, the encoder decided
        p2 = p1; p1 = s;
    }
    return false;
}

}  // namespace dect2::narrow
