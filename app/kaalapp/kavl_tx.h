// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// KAVL video transmit for the app: a video file (ffmpeg encodes it) -> KAVL IQ at the profile's rate (4 x the symbol rate), pulled with read().
#pragma once
#include "tx_engine.h"

#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <string>

class KavlTx {
public:
    struct Settings {
        int profile = 4;          // kavl::videoProfile
        int fec = 0;              // erasure protection (kavl_fec.h)
        std::string file;         // the video file
        std::string callsign;     // the station ID in the frame headers ("" sends none)
        std::string station;      // the station name the signal announces ("" sends none)
        bool loop = true;         // the programme repeats like a radio; false: once, then finished()
    };
    explicit KavlTx(const Settings& s);
    ~KavlTx();
    void prepare();                       // encode in the background
    bool preparing() const { return eng_.preparing(); }
    bool ready() const { return eng_.ready(); }
    float progress() const { return eng_.progress(); }
    std::string message();                // what the encode or the transmitter says
    bool start();                         // false: not ready, see message()
    void stop();
    double sampleRate() const;            // of the IQ
    size_t read(kavl::cf* out, size_t max);   // IQ that is ready now (0: nothing yet); the modulator waits while 4 s are unread
    bool finished();                      // a programme that is not looped ended and everything was read
private:
    struct Sink;
    Settings s_;
    TxEngine eng_;
    std::shared_ptr<Sink> sink_;
};
