// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The distribution matcher: every data block comes back, the composition is exact, and little rate is lost.
#include "dect2/kaalm/dm.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <random>

static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { g_fail++; printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

int main() {
    using dect2::kaalm::DistributionMatcher;
    // every index of a small block: 5!/(3! 1! 1!) = 20 orderings, 4 data bits
    {
        DistributionMatcher m({3, 1, 1});
        CHECK(m.symbols() == 5 && m.bits() == 4, "small block: %d symbols, %d bits", m.symbols(), m.bits());
        std::vector<std::vector<uint8_t>> seen;
        for (int v = 0; v < 16; v++) {
            uint8_t d[4], a[5], back[4];
            for (int i = 0; i < 4; i++) d[i] = (v >> (3 - i)) & 1;
            m.encode(d, a);
            CHECK(m.decode(a, back) && std::equal(d, d + 4, back), "index %d does not come back", v);
            seen.emplace_back(a, a + 5);
        }
        std::sort(seen.begin(), seen.end());
        CHECK(std::unique(seen.begin(), seen.end()) == seen.end(), "two indices give the same block");
        const uint8_t wrong[5] = {0, 0, 0, 0, 0};
        uint8_t back[4];
        CHECK(!m.decode(wrong, back), "a wrong composition is accepted");
    }
    std::mt19937 rng(3);
    const struct { int amps, n, bits; } cases[] = {{4, 768, 960}, {8, 576, 1150}, {8, 1536, 3100}};
    for (const auto& c : cases) {
        const DistributionMatcher m = DistributionMatcher::forBits(c.amps, c.n, c.bits);
        CHECK(m.symbols() == c.n && m.bits() >= c.bits && m.bits() < c.bits + 40, "%d x %d: %d bits for %d wanted", c.amps, c.n, m.bits(), c.bits);
        double h = 0;
        for (int k : m.counts()) if (k) { const double p = (double)k / c.n; h -= p * std::log2(p); }
        const double loss = h - (double)m.bits() / c.n;
        CHECK(loss >= 0 && loss < 0.06, "%d x %d: %.3f bit per symbol lost", c.amps, c.n, loss);
        std::vector<uint8_t> d((size_t)m.bits()), a((size_t)c.n), back((size_t)m.bits());
        double sec = 0;
        for (int t = 0; t < 10; t++) {
            for (auto& b : d) b = t == 0 ? 0 : t == 1 ? 1 : rng() & 1;
            const auto t0 = std::chrono::steady_clock::now();
            m.encode(d.data(), a.data());
            const bool ok = m.decode(a.data(), back.data());
            sec += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            std::vector<int> count((size_t)c.amps);
            for (uint8_t v : a) count[v]++;
            CHECK(count == m.counts(), "%d x %d: composition differs", c.amps, c.n);
            CHECK(ok && back == d, "%d x %d: block %d does not come back", c.amps, c.n, t);
        }
        printf("%d amplitudes x %d: %d bits, %.3f bit/symbol lost, %.2f ms per block both ways\n", c.amps, c.n, m.bits(), loss, sec * 100);
    }
    if (g_fail) { printf("%d FAILED\n", g_fail); return 1; }
    printf("OK\n");
    return 0;
}
