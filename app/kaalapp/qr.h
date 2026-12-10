// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// A small QR code maker (ISO/IEC 18004): bytes, error correction level L, versions 1 to 10 (up to 271 bytes). Enough for a station's links.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

namespace kaalapp {

struct Qr {
    int size = 0;                 // modules per side, 0: the text does not fit
    std::vector<uint8_t> dark;    // size x size, row by row
    bool at(int x, int y) const { return dark[(size_t)(y * size + x)] != 0; }
};

namespace qrdetail {
inline uint8_t mul(uint8_t a, uint8_t b) {   // GF(256) with 0x11D
    int r = 0;
    for (int i = 7; i >= 0; i--) { r = (r << 1) ^ ((r >> 7) * 0x11D); r ^= ((b >> i) & 1) * a; }
    return (uint8_t)r;
}
inline std::vector<uint8_t> reedSolomon(const std::vector<uint8_t>& data, int n) {
    std::vector<uint8_t> gen((size_t)n, 0);
    gen[(size_t)n - 1] = 1;
    uint8_t root = 1;
    for (int i = 0; i < n; i++) {
        for (int j = 0; j < n; j++) { gen[(size_t)j] = mul(gen[(size_t)j], root); if (j + 1 < n) gen[(size_t)j] ^= gen[(size_t)j + 1]; }
        root = mul(root, 2);
    }
    std::vector<uint8_t> rem((size_t)n, 0);
    for (uint8_t b : data) {
        const uint8_t f = (uint8_t)(b ^ rem[0]);
        rem.erase(rem.begin());
        rem.push_back(0);
        for (int i = 0; i < n; i++) rem[(size_t)i] ^= mul(gen[(size_t)i], f);
    }
    return rem;
}
}  // namespace qrdetail

inline Qr makeQr(const std::string& text) {
    static const int kEcc[11] = {0, 7, 10, 15, 20, 26, 18, 20, 24, 30, 18};
    static const int kBlocks[11] = {0, 1, 1, 1, 1, 1, 2, 2, 2, 2, 4};
    int v = 1, raw = 0, cap = 0;
    for (; v <= 10; v++) {
        int bits = (16 * v + 128) * v + 64;
        if (v >= 2) { const int n = v / 7 + 2; bits -= (25 * n - 10) * n - 55; }
        if (v >= 7) bits -= 36;
        raw = bits / 8;
        cap = raw - kEcc[v] * kBlocks[v];
        if ((int)text.size() + (v < 10 ? 2 : 3) <= cap) break;
    }
    Qr q;
    if (v > 10 || text.empty()) return q;

    std::vector<uint8_t> bits;
    auto put = [&](uint32_t val, int n) { for (int i = n - 1; i >= 0; i--) bits.push_back((val >> i) & 1); };
    put(4, 4);
    put((uint32_t)text.size(), v < 10 ? 8 : 16);
    for (unsigned char c : text) put(c, 8);
    put(0, std::min(4, cap * 8 - (int)bits.size()));
    while (bits.size() % 8) bits.push_back(0);
    for (uint8_t pad = 0xEC; (int)bits.size() < cap * 8; pad ^= 0xEC ^ 0x11) put(pad, 8);
    std::vector<uint8_t> data((size_t)cap, 0);
    for (size_t i = 0; i < bits.size(); i++) data[i / 8] |= (uint8_t)(bits[i] << (7 - i % 8));

    // split into blocks (the later ones are one byte longer), add error correction, interleave
    const int nb = kBlocks[v], ne = kEcc[v], shortLen = cap / nb, longFrom = nb - cap % nb;
    std::vector<std::vector<uint8_t>> d, e;
    for (int b = 0, at = 0; b < nb; b++) {
        const int len = shortLen + (b >= longFrom ? 1 : 0);
        d.emplace_back(data.begin() + at, data.begin() + at + len);
        e.push_back(qrdetail::reedSolomon(d.back(), ne));
        at += len;
    }
    std::vector<uint8_t> all;
    for (int i = 0; i <= shortLen; i++) for (const auto& b : d) if (i < (int)b.size()) all.push_back(b[(size_t)i]);
    for (int i = 0; i < ne; i++) for (const auto& b : e) all.push_back(b[(size_t)i]);

    const int n = 17 + 4 * v;
    q.size = n;
    q.dark.assign((size_t)(n * n), 0);
    std::vector<uint8_t> fixed((size_t)(n * n), 0);
    auto set = [&](int x, int y, bool on) { if (x >= 0 && y >= 0 && x < n && y < n) { q.dark[(size_t)(y * n + x)] = on; fixed[(size_t)(y * n + x)] = 1; } };
    for (int i = 0; i < n; i++) { set(6, i, i % 2 == 0); set(i, 6, i % 2 == 0); }
    auto finder = [&](int cx, int cy) {
        for (int y = -4; y <= 4; y++)
            for (int x = -4; x <= 4; x++) { const int r = std::max(std::abs(x), std::abs(y)); set(cx + x, cy + y, r != 2 && r != 4); }
    };
    finder(3, 3); finder(n - 4, 3); finder(3, n - 4);
    if (v >= 2) {
        std::vector<int> pos{6};
        const int count = v / 7 + 2, step = count == 2 ? n - 13 : (n - 13) / 2;
        if (count == 3) pos.push_back(6 + step);
        pos.push_back(n - 7);
        for (int cy : pos)
            for (int cx : pos) {
                if ((cx == 6 && cy == 6) || (cx == 6 && cy == n - 7) || (cx == n - 7 && cy == 6)) continue;
                for (int y = -2; y <= 2; y++) for (int x = -2; x <= 2; x++) set(cx + x, cy + y, std::max(std::abs(x), std::abs(y)) != 1);
            }
    }
    // format: level L (01), mask 0
    const int fmtData = 1 << 3;
    int rem = fmtData;
    for (int i = 0; i < 10; i++) rem = (rem << 1) ^ ((rem >> 9) * 0x537);
    const int fmt = ((fmtData << 10) | rem) ^ 0x5412;
    auto f = [&](int i) { return ((fmt >> i) & 1) != 0; };
    for (int i = 0; i <= 5; i++) set(8, i, f(i));
    set(8, 7, f(6)); set(8, 8, f(7)); set(7, 8, f(8));
    for (int i = 9; i < 15; i++) set(14 - i, 8, f(i));
    for (int i = 0; i < 8; i++) set(n - 1 - i, 8, f(i));
    for (int i = 8; i < 15; i++) set(8, n - 15 + i, f(i));
    set(8, n - 8, true);
    if (v >= 7) {
        int r = v;
        for (int i = 0; i < 12; i++) r = (r << 1) ^ ((r >> 11) * 0x1F25);
        const long ver = ((long)v << 12) | r;
        for (int i = 0; i < 18; i++) { const bool on = (ver >> i) & 1; set(n - 11 + i % 3, i / 3, on); set(i / 3, n - 11 + i % 3, on); }
    }
    // data zigzags up and down in column pairs from the right, masked with (x + y) even
    size_t bit = 0;
    for (int right = n - 1; right >= 1; right -= 2) {
        if (right == 6) right = 5;
        for (int i = 0; i < n; i++)
            for (int j = 0; j < 2; j++) {
                const int x = right - j, y = ((right + 1) & 2) == 0 ? n - 1 - i : i;
                if (fixed[(size_t)(y * n + x)]) continue;
                bool on = false;
                if (bit < all.size() * 8) { on = (all[bit / 8] >> (7 - bit % 8)) & 1; bit++; }
                q.dark[(size_t)(y * n + x)] = on != ((x + y) % 2 == 0);
            }
    }
    return q;
}

}  // namespace kaalapp
