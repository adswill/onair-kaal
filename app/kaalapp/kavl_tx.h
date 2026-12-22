// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// KAVL video transmit for the app: a video file or a camera, encoded by ffmpeg as it is sent (nothing is encoded first, the IQ starts within a second or
// two) -> KAVL IQ at the profile's rate (4 x the symbol rate), pulled with read(). Windows has no live encoder: a file is encoded first there (prepare()).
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
        int source = 0;           // 0: the video file, 1: the camera (macOS)
        std::string file;         // the video file
        int camera = 0;           // the camera's number (listCaptureDevices); -1: a test pattern with a tone, no camera is opened
        int mic = -1;             // the microphone's number; -1: none
        std::string callsign;     // the station ID in the frame headers ("" sends none)
        std::string station;      // the station name the signal announces ("" sends none)
        bool loop = true;         // the programme repeats like a radio; false: once, then finished()
    };
    explicit KavlTx(const Settings& s);
    ~KavlTx();
    static bool cameraSupported();        // false: the camera choice is shown disabled
    static std::string cameraWhyNot();    // the plain reason when it is not supported ("" when it is)
    bool usesPrepare() const;             // encode the whole file first (no system needs it now)
    void prepare();                       // encode in the background (only when usesPrepare())
    bool preparing() const { return eng_.preparing(); }
    bool ready() const { return usesPrepare() ? eng_.ready() : true; }
    float progress() const { return eng_.progress(); }
    std::string message();                // what the encode or the transmitter says
    bool start();                         // false: not ready or the encoder did not start, see message()
    void stop();
    double sampleRate() const;            // of the IQ
    size_t read(kavl::cf* out, size_t max);   // IQ that is ready now (0: nothing yet); the modulator waits while 4 s are unread
    void wait(int ms);                    // sleeps until IQ is ready, the end or a stop, at most ms (instead of polling read())
    bool finished();                      // a programme that is not looped ended and everything was read
private:
    struct Sink;
    Settings s_;
    TxEngine eng_;
    std::shared_ptr<Sink> sink_;
};
