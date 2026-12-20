// KAAN-TV: analog television in 470 kHz. 20 frames a second, 512 x 288 (landscape) or 288 x 512 (portrait), colour or black and white,
// stereo sound to 15 kHz and a little data (station name, pictures). The picture and the sound are analog values; only a short note per
// 0.2 s (how strongly each part was sent) and the data are digital.
// Copyright (c) 2026 adswill. All rights reserved. See LICENSE-KAAN.
#pragma once
#include <complex>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace kaan {

constexpr double kTvFs = 512000;          // the signal's sample rate, both ways
constexpr double kTvChannelHz = 470000;   // occupied channel
constexpr int kTvFps = 20;
constexpr int kTvGroup = 4;               // frames sent together (0.2 s)
constexpr double kTvSoundFs = 30720;      // sound sample rate, stereo
constexpr int kTvSoundPerGroup = 6144;    // sound samples per channel per group
constexpr int kTvDataBytes = 64;          // data bytes per group (320 bytes a second)
enum class TvShape : uint8_t { Landscape = 0, Portrait = 1 };
inline int tvWidth(TvShape s) { return s == TvShape::Landscape ? 512 : 288; }
inline int tvHeight(TvShape s) { return s == TvShape::Landscape ? 288 : 512; }
inline size_t tvFrameBytes(TvShape) { return 512 * 288 * 3 / 2; }   // 8-bit YUV 4:2:0, the same size either way

class TvModulator {
public:
    TvModulator();
    ~TvModulator();
    void setShape(TvShape s);
    void setColour(bool on);
    // One group: kTvGroup frames (YUV 4:2:0 in the current shape, back to back), kTvSoundPerGroup stereo pairs in [-1, 1], up to kTvDataBytes
    // of data. Appends 0.2 s of signal (102400 samples) at kTvFs to out, RMS 1.
    void group(const uint8_t* frames, const float* lr, const uint8_t* data, size_t dataLen, std::vector<std::complex<float>>& out);
    static size_t samplesPerGroup();
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

struct TvStatus {
    bool locked = false;
    double offsetHz = 0;
    double snrDb = 0;
    TvShape shape = TvShape::Landscape;
    bool colour = true;
    uint64_t groups = 0, lostGroups = 0;   // groups shown, and groups whose note did not arrive (the picture stays)
};

class TvDemodulator {
public:
    TvDemodulator();
    ~TvDemodulator();
    void reset();
    void process(const std::complex<float>* in, size_t n);   // at kTvFs, centred on the channel
    // frames ready to show, oldest first, each tvFrameBytes(); their shape is the status's
    bool takeFrame(std::vector<uint8_t>& yuv, TvShape& shape);
    size_t soundReady() const;          // stereo pairs at kTvSoundFs
    void takeSound(std::vector<float>& lr);
    bool takeData(std::vector<uint8_t>& data);   // one group's data bytes, as sent
    TvStatus status() const;
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

}  // namespace kaan
