// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// KASI in the app's receiver (kaan/kasi.h, closed library): pictures in one SSB voice channel. Runs only in the Listen mode KASI. The input
// becomes upper-sideband audio at 48 kHz, and at 96 and 192 kHz when the input rate allows (the 32k and 48k sizes); on its own thread the audio is searched
// for sends. A send still arriving is shown as it comes; every finished send goes to a kasi::Combiner so repeats sharpen the picture; each picture is kept (the last few).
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
    std::string callsign, mode;     // mode: 2k to 48k
    double snrDb = 0;
    int quality = 0, reach = 0;     // the variant the receiver found: 0 Normal, 1 High/Far, 2 Best/Very far
    int rev = 0;                    // grows with every new picture, and every time more repeats sharpen it
    double heard = 1;               // part of the send that was heard (a cut send still gives a blurrier whole picture)
    int takes = 1;                  // sends combined into this picture (Send again and again)
};
struct KasiView {
    bool on = false;                // listening, with audio coming in
    int stage = 0;                  // 0 nothing heard, 1 a send was found, 3 a picture was decoded
    std::vector<KasiPicture> pictures;   // newest first, at most 4
    bool arriving = false;          // a send is still coming in: live shows the picture so far
    KasiPicture live;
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
