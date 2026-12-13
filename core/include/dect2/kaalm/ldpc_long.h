// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KAAL-M long-block quasi-cyclic LDPC family.
//
// Base matrix: 24 block columns, 24 * (1 - R) block rows, circulant size Z (block length n = 24 Z: Z = 96 .. 256 gives 2304 .. 6144
// bits). The parity part is a dual diagonal (one weight-3 column), so encoding is a few cyclic XORs. The information part is built
// by a progressive-edge-growth style search on the base graph: rows are chosen by lowest degree, circulant shifts are drawn from a
// seeded generator and rejected when they close a 4-cycle of the lifted graph. The matrix depends only on (rate, Z, seed), so the
// encoder and the decoder always agree. Decoder: layered normalised min-sum with early stop on a zero syndrome.
//
// The strong family (LdpcLong::strong) has the same shape, encoder and interface, but its information part is a fixed table of optimised base
// matrices (ldpc_strong.inc) whose shifts avoid 6-cycles as well where they can, and it is meant for blocks of up to 12288 bits (Z = 512).
// LLR convention: positive = bit 0. Codeword layout: [k information bits][n - k parity bits].
#pragma once
#include <cstdint>
#include <memory>
#include <vector>

namespace dect2::kaalm {

// Which codes a signal is sent with. First: every version so far. Strong: longer, optimised codes (and another OFDM seed, profile.h).
enum class CodeFamily : uint8_t { First = 0, Strong = 1 };
constexpr int kNumCodeFamilies = 2;
// Longest codeword of a family in bits: a level is cut into the fewest codewords that respect it.
constexpr int maxCodewordBits(CodeFamily f) { return f == CodeFamily::Strong ? 12288 : 3072; }
constexpr int kStrongMinKb = 8, kStrongMaxKb = 21;   // rates the strong family has a matrix for

enum class LdpcRate { R13, R12, R23, R34 };

class LdpcLong {
public:
    explicit LdpcLong(LdpcRate rate, int Z = 192, uint32_t seed = 1);
    // Any rate kb / 24 (kb = information block columns, 1..21); same construction as the named rates.
    LdpcLong(int infoBlocks, int Z, uint32_t seed);
    // The strong family's code of rate kb / 24 (kStrongMinKb..kStrongMaxKb). Built once per (kb, Z) and shared.
    static std::shared_ptr<const LdpcLong> strong(int kb, int Z);
    int n() const { return nb_ * Z_; }
    int k() const { return kb_ * Z_; }
    int Z() const { return Z_; }
    double rate() const { return (double)kb_ / nb_; }
    // info: k() bits (0/1), cw: n() bits.
    void encode(const uint8_t* info, uint8_t* cw) const;
    bool checkSyndrome(const uint8_t* cw) const;
    struct Result { int iterations = 0; bool converged = false; };
    // llr: n() soft bits in, post: n() posterior LLRs out (may be null), hard: n() decided bits out (may be null).
    Result decode(const float* llr, float* post, uint8_t* hard, int maxIter = 50, float alpha = 0.8f) const;
    // The same algorithm, a whole circulant at a time instead of check by check, which compilers turn into SIMD code. Same decisions and posteriors.
    // alpha 0.86 is the best of 0.75 .. 0.96 for every strong matrix at n = 12288; 0.75 costs the low rates 0.4 dB (12/24) to over 2 dB (8/24).
    Result decodeFast(const float* llr, float* post, uint8_t* hard, int maxIter = 50, float alpha = 0.86f) const;
    // 4-cycles in the base-matrix lift (0 for a clean construction), for tests.
    int fourCycles() const;
    // Circulant shift of the block at (block row, block column), -1 = empty: row z of it checks bit (z + shift) % Z. For tests.
    int shiftAt(int row, int col) const;
private:
    LdpcLong() = default;
    struct Entry { int col; int shift; };
    int nb_ = 24, mb_ = 0, kb_ = 0, Z_ = 0;
    std::vector<std::vector<Entry>> rows_;   // per block row
};

}  // namespace dect2::kaalm
