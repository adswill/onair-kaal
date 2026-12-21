// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// KASI in the app's receiver (kaan/kasi.h, closed library): pictures in one SSB voice channel. Runs only in the Listen mode KASI. The input
// becomes 48 kHz upper-sideband audio; on its own thread the audio is searched for sends and each decoded picture is kept (the last few).
#pragma once
#include <cstdint>
#include "dect2/common/ring.h"
#include <complex>
#include <memory>
#include <string>
#include <vector>

namespace kaalapp {

struct KasiPicture {
    int w = 0, h = 0;
    std::vector<uint8_t> rgb;       // w * h * 3
    std::string callsign, mode;     // mode: 2k, 4k or 8k
    double snrDb = 0;
    int quality = 0, reach = 0;     // the variant the receiver found: 0 Normal, 1 High/Far, 2 Best/Very far
    int rev = 0;                    // grows with every new picture
};
struct KasiView {
    bool on = false;                // listening, with audio coming in
    int stage = 0;                  // 0 nothing heard, 1 a send was found, 3 a picture was decoded
    std::vector<KasiPicture> pictures;   // newest first, at most 4
};

class KasiLane {
public:
    KasiLane();
    ~KasiLane();
    void configure(double inputRateHz);
    void clear();
    void setAsync(bool on);                 // the decoder always has its own thread; async only matters for flush()
    void feed(const std::complex<float>* iq, size_t n);
    void flush();                           // waits for what was fed to be searched
    KasiView view() const;
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

std::string kasiVariantText(int quality, int reach);   // "High quality, Far reach"
bool saveKasiPicture(const KasiPicture& p, const std::string& path);   // PNG

}  // namespace kaalapp
