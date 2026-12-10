// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Distribution matcher for constellation shaping: turns data bits into a block of amplitudes with a fixed composition (so many small ones,
// fewer large ones), and back. The block is the data read as a number, used as the index into all orderings of that composition
// (constant composition distribution matching, computed exactly with long integers).
#pragma once
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace dect2::kaalm {

class DistributionMatcher {
public:
    // counts[a]: how many times amplitude a occurs in a block.
    explicit DistributionMatcher(std::vector<int> counts) : counts_(std::move(counts)) {
        for (int c : counts_) n_ += c;
        // the number of orderings, n! / prod c!, built one factor at a time (every partial product is a whole number)
        total_ = {1};
        int placed = 0;
        for (int c : counts_)
            for (int i = 1; i <= c; i++) { mul(total_, (uint32_t)++placed); div(total_, (uint32_t)i); }
        bits_ = bitLength(total_) - 1;
    }
    // Maxwell-Boltzmann composition of `n` amplitudes (levels 1, 3, 5, ...) whose block carries at least `bits` bits, with the least energy.
    static DistributionMatcher forBits(int amplitudes, int n, int bits) {
        double lo = 0, hi = 4;
        for (int it = 0; it < 40; it++) {
            const double nu = (lo + hi) / 2;
            if (DistributionMatcher(composition(amplitudes, n, nu)).bits() >= bits) lo = nu; else hi = nu;
        }
        return DistributionMatcher(composition(amplitudes, n, lo));
    }
    static std::vector<int> composition(int amplitudes, int n, double nu) {
        std::vector<double> p((size_t)amplitudes);
        double sum = 0;
        for (int a = 0; a < amplitudes; a++) { const double l = 2 * a + 1; sum += p[(size_t)a] = std::exp(-nu * (l * l - 1)); }
        std::vector<int> c((size_t)amplitudes);
        int used = 0;
        for (int a = amplitudes - 1; a > 0; a--) used += c[(size_t)a] = (int)std::floor(n * p[(size_t)a] / sum);
        c[0] = n - used;
        return c;
    }
    int symbols() const { return n_; }
    int bits() const { return bits_; }                   // data bits per block
    const std::vector<int>& counts() const { return counts_; }

    // data: bits() values 0/1, out: symbols() amplitude indices.
    void encode(const uint8_t* data, uint8_t* out) const {
        Big v(total_.size(), 0), t = total_, part;
        for (int i = 0; i < bits_; i++) {
            const int b = bits_ - 1 - i;
            if (data[i]) v[(size_t)b / 32] |= 1u << (b % 32);
        }
        std::vector<int> left = counts_;
        for (int pos = 0, rest = n_; pos < n_; pos++, rest--)
            for (size_t a = 0; a < left.size(); a++) {
                if (!left[a]) continue;
                part = t; mul(part, (uint32_t)left[a]); div(part, (uint32_t)rest);   // orderings that start with amplitude a
                if (less(v, part)) { out[pos] = (uint8_t)a; left[a]--; t = part; break; }
                sub(v, part);
            }
    }
    // The inverse. False when `amps` is not a block this matcher can produce (a decoding error).
    bool decode(const uint8_t* amps, uint8_t* data) const {
        Big v(total_.size(), 0), t = total_, part;
        std::vector<int> left = counts_;
        for (int pos = 0, rest = n_; pos < n_; pos++, rest--) {
            const size_t want = amps[pos];
            if (want >= left.size() || !left[want]) return false;
            for (size_t a = 0; a < want; a++) {
                if (!left[a]) continue;
                part = t; mul(part, (uint32_t)left[a]); div(part, (uint32_t)rest);
                add(v, part);
            }
            mul(t, (uint32_t)left[want]); div(t, (uint32_t)rest);
            left[want]--;
        }
        if (bitLength(v) > bits_) return false;
        for (int i = 0; i < bits_; i++) { const int b = bits_ - 1 - i; data[i] = (v[(size_t)b / 32] >> (b % 32)) & 1; }
        return true;
    }

private:
    using Big = std::vector<uint32_t>;   // little endian
    static void mul(Big& x, uint32_t m) {
        uint64_t carry = 0;
        for (uint32_t& w : x) { const uint64_t r = (uint64_t)w * m + carry; w = (uint32_t)r; carry = r >> 32; }
        if (carry) x.push_back((uint32_t)carry);
    }
    static void div(Big& x, uint32_t d) {
        uint64_t rem = 0;
        for (size_t i = x.size(); i-- > 0;) { const uint64_t cur = (rem << 32) | x[i]; x[i] = (uint32_t)(cur / d); rem = cur % d; }
        while (x.size() > 1 && !x.back()) x.pop_back();
    }
    static uint32_t at(const Big& x, size_t i) { return i < x.size() ? x[i] : 0; }
    static bool less(const Big& a, const Big& b) {
        for (size_t i = a.size() > b.size() ? a.size() : b.size(); i-- > 0;)
            if (at(a, i) != at(b, i)) return at(a, i) < at(b, i);
        return false;
    }
    static void sub(Big& a, const Big& b) {   // a >= b
        int64_t borrow = 0;
        for (size_t i = 0; i < a.size(); i++) { const int64_t r = (int64_t)a[i] - at(b, i) - borrow; borrow = r < 0; a[i] = (uint32_t)r; }
    }
    static void add(Big& a, const Big& b) {
        uint64_t carry = 0;
        for (size_t i = 0; i < a.size() || i < b.size() || carry; i++) {
            if (i == a.size()) a.push_back(0);
            const uint64_t r = (uint64_t)a[i] + at(b, i) + carry; a[i] = (uint32_t)r; carry = r >> 32;
        }
    }
    static int bitLength(const Big& x) {
        for (size_t i = x.size(); i-- > 0;)
            if (x[i]) { int b = 32; while (!(x[i] >> (b - 1))) b--; return (int)i * 32 + b; }
        return 0;
    }
    std::vector<int> counts_;
    int n_ = 0, bits_ = 0;
    Big total_;
};

}  // namespace dect2::kaalm
