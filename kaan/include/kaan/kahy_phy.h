// KAHY-TV physical layer: OFDM, pilots, soft QPSK, strong LDPC rate 1/3 (one stream).
// Copyright (c) 2026 adswill. All rights reserved. See LICENSE-KAAN.
#pragma once
#include <complex>
#include <cstdint>
#include <memory>
#include <vector>

namespace kaan::kahyphy {
using cf = std::complex<float>;
constexpr double kFs = 512000;
constexpr int N = 2048, CP = 128, SYM = N + CP, NPRE = 2, NDATA = 45, FRAME = 102400;   // 0.2 s: 47 symbols + a 128 sample gap
constexpr int KMAX = 940;                                                                 // carriers -940..940 without 0: 470 kHz
constexpr float PILOT_A = 1.5f;                                                           // pilot amplitude, every 8th carrier

struct Layout {
    int cellsPerSym, cells, bits, ncw, Z;   // bits: coded bits a layer has (2 per cell)
    static constexpr int kb1 = 8;
    int n() const { return 24 * Z; }
    int k1() const { return kb1 * Z; }
    int bytes1() const { return k1() / 8; }   // per codeword
};
const Layout& layout();

class Tx {
public:
    Tx();
    ~Tx();
    // l1: ncw * bytes1 bytes; appends FRAME samples (RMS 1)
    void frame(const uint8_t* l1, std::vector<cf>& out);
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

struct RxFrame {
    double snrDb = 0, cfoHz = 0;       // cell SNR (Es/N0) from the pilots, carrier offset
    std::vector<uint8_t> l1;           // payload bytes, ncw * bytes1
    std::vector<char> ok1;             // codeword decoded (zero syndrome)
};

class Rx {
public:
    Rx();
    ~Rx();
    void reset();
    void process(const cf* in, size_t n);
    bool take(RxFrame& f);
    bool locked() const;
    double cfoHz() const;
    uint64_t lostSyncs() const;
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};
}  // namespace kaan::kahyphy
