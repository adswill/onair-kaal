// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// KAHY-TV (KA Hybrid TV) transmit for the app: a video file or the test picture is encoded by ffmpeg as it is sent (AV1 + KAVA sound, the packets of
// kavl_av.h) -> one KAHY frame (OFDM, 470 kHz, 0.2 s, kaan/kahy_phy.h) per 0.2 s, IQ at 512 kS/s pulled with read().
// SEAM: the picture path is only LiveFeed (one AV1 stream at the rate the weakest picture class allows). The fill-up coder (a small base plus
// refinements in codeword classes) replaces pump() in kahy_tx.cpp and the packet parser in kahy_lane.cpp; the PHY above them stays as it is.
#pragma once
#include <atomic>
#include <complex>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace kavl { struct Modcod; }
const kavl::Modcod& kahyContainerModcod();   // the KAHY frame as the container layer (kavl_av.h) sees it: code words of the PHY's size, no erasure protection

class KahyTx {
public:
    struct Settings {
        std::string file;      // the video; empty: a test picture with a tone
        bool loop = true;
        int width = 640, height = 360, fps = 30;
    };
    explicit KahyTx(const Settings& s);
    ~KahyTx();
    static constexpr double kRate = 512000;      // IQ rate
    static constexpr double kChannelHz = 470000;
    bool start();                                // false: see message()
    void stop();
    size_t read(std::complex<float>* out, size_t max);   // IQ that is ready now (0: nothing yet)
    bool finished() const;
    std::string message() const;
    static double payloadKbps();                 // what the signal carries for the pictures and the sound, together
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};
