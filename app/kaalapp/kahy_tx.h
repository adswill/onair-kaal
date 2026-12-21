// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// KAHY-TV (KA Hybrid TV, v6) transmit for the app, on the library's streaming API (kaan/kahy.h): the video is encoded in four picture levels
// (file mode: streaming, the encoders run just ahead of the transmitter; optionally prepared first), KAVA sound at 8 kbit/s goes in the floor layer, IQ at 512 kS/s is pulled with read().
#pragma once
#include <atomic>
#include <complex>
#include <memory>
#include <string>
#include <thread>
#include <vector>

class KahyTx {
public:
    struct Settings {
        std::string file;      // the video; empty: a test picture with a tone (made with ffmpeg)
        bool loop = true;      // the video again (the next round is started in good time: no gap)
        bool prepareFirst = false;   // encode the whole video before sending (best picture, takes a moment, all cores); default: streaming, on air in about a second
        double maxSec = 120;   // the first seconds of the video that are prepared and sent
    };
    explicit KahyTx(const Settings& s);
    ~KahyTx();
    static constexpr double kRate = 512000;      // IQ rate
    static constexpr double kChannelHz = 350000;
    bool start();                                // streaming: returns in about a second; prepareFirst: blocks while the video is prepared (message() says how far); false: see message()
    void stop();
    size_t read(std::complex<float>* out, size_t max);   // IQ that is ready now (0: nothing yet)
    bool finished() const;
    std::string message() const;
    static bool toolsPresent(std::string& why);  // ffmpeg and SvtAv1EncApp can be found
    static double payloadKbps();                 // the picture of the best level, in kbit/s
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};
