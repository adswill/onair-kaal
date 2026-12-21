// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// KAVL video receive for the app: IQ in -> the latest picture (RGB), the sound (pulled), the station information and the count of lost packets.
#pragma once
#include "rx_engine.h"

#include <cstdint>
#include <memory>
#include <vector>

// 8-bit YUV 4:2:0 planes (tightly packed, U and V half size) -> NV12 (Y, then U and V interleaved; w even): what the GPU takes, which turns it into
// RGB itself (BT.709, limited range), so the CPU does no per-pixel colour work. nv12 is resized to w * h * 3 / 2.
void kavlYuvToNv12(const uint8_t* y, const uint8_t* u, const uint8_t* v, int w, int h, std::vector<uint8_t>& nv12);

class KavlRx {
public:
    // sampleRate: of the IQ pushed in. profile -1: find it from the signal.
    KavlRx(double sampleRate, int profile = -1);
    ~KavlRx();
    bool start();
    void stop();
    void push(const kavl::cf* x, size_t n);   // waits while the receiver is more than 0.5 s behind
    struct Picture {
        int w = 0, h = 0;
        std::vector<uint8_t> nv12;   // w * h * 3 / 2 (the GPU converts it)
    };
    bool latestPicture(Picture& p);   // true when a picture newer than the last one given is there
    size_t readAudio(float* out, size_t frames);   // 48 kHz stereo floats; silence for what is missing; returns the real frames
    bool station(RxEngine::StationView& v) { v = eng_.station(); return v.any; }
    RxEngine::Stats stats() { return eng_.stats(); }
    double delaySec() { return player_.status().delaySec; }   // from the encoder of the transmitter to the screen; -1 = not known
    double soundMs() { return player_.status().soundMs; }        // KAVA sound put out so far
    double soundGapMs() { return player_.status().soundGapMs; }  // the silence in it (the output would have run dry)
    double soundLagMs() { return player_.status().soundLagMs; }  // how far the sound plays behind the picture
    long shown() { return player_.status().shown; }
    long skipped() { return player_.status().late; }   // pictures not shown because the next was due too
    long lost() { return eng_.stats().lost; }
    long frames() { return eng_.stats().frames; }
    const std::string& error() const { return eng_.error(); }
private:
    struct Source;
    Player player_;
    RxEngine eng_;
    Source* src_ = nullptr;   // owned by eng_ while it runs
    double fs_;
    int profile_;
    std::vector<uint8_t> y_, u_, v_;
};
